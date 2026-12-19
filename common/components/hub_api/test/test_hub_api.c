/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Host tests of hub_api (docs/control-api.md): states, the guard table, routes, what a profile change
 * interrupts, the USB card check, findings and their dismissals, and the texts (the same as
 * tools/api_sim writes).
 */
#include <stdio.h>
#include <string.h>

#include "hub_api.h"
#include "router.h"
#include "router_profile.h"
#include "show_profile.h"
#include "unity.h"

void run_np_tests(void); /* test_np.c */
void run_cc_tests(void); /* test_cc.c: captions (2026-10-07) */
void run_lsn_tests(void); /* test_lsn.c: listeners (2026-10-18) */
void run_chain_tests(void); /* test_chain.c: the Auracast chain (2026-10-24) */
void run_cache_tests(void); /* test_cache.c: the answer cache of the polled reads (2026-10-26) */
void run_net_tests(void);   /* test_net.c: the hub's address and restart (2026-10-26) */
void run_stereo_tests(void); /* test_stereo.c: stereo, the hub's id and the line out (2026-10-28) */
void run_role_tests(void);   /* test_role.c: each version's role, the film's original language (2026-10-29) */
void run_panel_tests(void);  /* test_panel.c: the panel's answer, the change counter, its reads (2026-11-03) */

static show_profile_t cinema(void)
{
    show_profile_t p;
    show_profile_default(&p, "Cinema");
    return p;
}

static hub_api_route_t R(int ch, int ch2)
{
    return (hub_api_route_t){(int8_t)ch, (int8_t)ch2};
}

/* ------------------------------------------------------------------------- */
/* States and errors                                                          */
/* ------------------------------------------------------------------------- */

static void test_states(void)
{
    TEST_ASSERT_EQUAL(HUB_API_SETUP, hub_api_state(false, false, false));
    TEST_ASSERT_EQUAL(HUB_API_ON_AIR, hub_api_state(false, true, false));
    TEST_ASSERT_EQUAL(HUB_API_ON_AIR, hub_api_state(false, false, true)); /* a board still broadcasting */
    TEST_ASSERT_EQUAL(HUB_API_SHOW, hub_api_state(true, false, false));
    TEST_ASSERT_EQUAL(HUB_API_SHOW, hub_api_state(true, true, true));
    TEST_ASSERT_EQUAL_STRING("setup", hub_api_state_name(HUB_API_SETUP));
    TEST_ASSERT_EQUAL_STRING("on_air", hub_api_state_name(HUB_API_ON_AIR));
    TEST_ASSERT_EQUAL_STRING("show", hub_api_state_name(HUB_API_SHOW));
}

static void test_error_names_and_http(void)
{
    static const struct {
        hub_api_err_t e;
        const char *name;
        int http;
    } t[] = {
        {HUB_API_OK, "OK", 200},
        {HUB_API_ERR_BAD_REQUEST, "BAD_REQUEST", 400},
        {HUB_API_ERR_BAD_ARG, "BAD_ARG", 400},
        {HUB_API_ERR_PIN_REQUIRED, "PIN_REQUIRED", 401},
        {HUB_API_ERR_PIN_WRONG, "PIN_WRONG", 403},
        {HUB_API_ERR_PIN_NOT_SET, "PIN_NOT_SET", 403},
        {HUB_API_ERR_NOT_FOUND, "NOT_FOUND", 404},
        {HUB_API_ERR_SHOW_MODE, "SHOW_MODE", 409},
        {HUB_API_ERR_CONFIRM_REQUIRED, "CONFIRM_REQUIRED", 409},
        {HUB_API_ERR_NO_SUGGESTION, "NO_SUGGESTION", 409},
        {HUB_API_ERR_INVALID, "INVALID", 422},
        {HUB_API_ERR_LOCKED_OUT, "LOCKED_OUT", 429},
        {HUB_API_ERR_NOT_SUPPORTED, "NOT_SUPPORTED", 501},
        {HUB_API_ERR_BUSY, "BUSY", 503},
        {HUB_API_ERR_NO_CARD, "NO_CARD", 503},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        TEST_ASSERT_EQUAL_STRING(t[i].name, hub_api_err_name(t[i].e));
        TEST_ASSERT_EQUAL_INT(t[i].http, hub_api_err_http(t[i].e));
    }
    TEST_ASSERT_EQUAL_STRING("?", hub_api_err_name((hub_api_err_t)99));
    TEST_ASSERT_EQUAL_INT(500, hub_api_err_http((hub_api_err_t)99));
}

/* ------------------------------------------------------------------------- */
/* Guards                                                                     */
/* ------------------------------------------------------------------------- */

/* Short names for the guard table below. */
#define G_Y HUB_API_OK
#define G_C HUB_API_ERR_CONFIRM_REQUIRED
#define G_S HUB_API_ERR_SHOW_MODE

/* control-api.md "Guards", for a change that is heard and not confirmed: SETUP, ON AIR, SHOW. */
static void test_guard_table(void)
{
    static const struct {
        hub_api_action_t act;
        hub_api_err_t want[3];
    } t[] = {
        {HUB_API_ACT_START, {G_Y, G_Y, G_S}},
        {HUB_API_ACT_STOP, {G_Y, G_C, G_C}},
        {HUB_API_ACT_SHOW_ON, {G_Y, G_Y, G_Y}},
        {HUB_API_ACT_ROUTING_TEST_ON, {G_Y, G_C, G_S}},
        {HUB_API_ACT_ROUTING_TEST_OFF, {G_Y, G_Y, G_Y}},
        {HUB_API_ACT_MONITOR_ON, {G_Y, G_Y, G_S}},
        {HUB_API_ACT_MONITOR_OFF, {G_Y, G_Y, G_Y}},
        {HUB_API_ACT_ROUTE, {G_Y, G_C, G_S}},
        {HUB_API_ACT_DISMISS, {G_Y, G_Y, G_Y}},
        {HUB_API_ACT_PROFILE_LOAD, {G_Y, G_C, G_S}},
        {HUB_API_ACT_PROFILE_FILE, {G_Y, G_Y, G_S}},
        {HUB_API_ACT_MONITOR_VOLUME, {G_Y, G_Y, G_Y}},
        {HUB_API_ACT_AURACAST_LATENCY, {G_Y, G_C, G_S}}, /* 2026-10-24 */
        {HUB_API_ACT_CHAN_MAP, {G_Y, G_Y, G_S}},
        {HUB_API_ACT_HUB_ADDRESS, {G_Y, G_Y, G_S}}, /* 2026-10-26 (between films: hub_api_film_check(), the caller's) */
        {HUB_API_ACT_RESTART, {G_Y, G_C, G_S}},
    };
    static const hub_api_state_t st[3] = {HUB_API_SETUP, HUB_API_ON_AIR, HUB_API_SHOW};
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
        for (int s = 0; s < 3; s++) {
            for (int from = HUB_API_FROM_TOUCH; from <= HUB_API_FROM_LAN; from++) {
                bool hc = true;
                hub_api_err_t e = hub_api_guard(st[s], t[i].act, true, false, (hub_api_origin_t)from, &hc);
                TEST_ASSERT_EQUAL_MESSAGE(t[i].want[s], e, hub_api_state_name(st[s]));
                TEST_ASSERT_FALSE(hc);
                /* Confirmed: every confirmation is given; show mode still refuses. */
                e = hub_api_guard(st[s], t[i].act, true, true, (hub_api_origin_t)from, NULL);
                TEST_ASSERT_EQUAL(t[i].want[s] == G_S ? G_S : G_Y, e);
                /* Nothing heard changes: no confirmation needed; show mode still refuses. */
                e = hub_api_guard(st[s], t[i].act, false, false, (hub_api_origin_t)from, NULL);
                TEST_ASSERT_EQUAL(t[i].want[s] == G_S ? G_S : G_Y, e);
            }
        }
    }
}

static void test_guard_leaving_show_mode(void)
{
    bool hc = false;
    /* The touchscreen's 2 s hold is the confirmation. */
    TEST_ASSERT_EQUAL(G_Y, hub_api_guard(HUB_API_SHOW, HUB_API_ACT_SHOW_OFF, true, false, HUB_API_FROM_TOUCH, &hc));
    TEST_ASSERT_FALSE(hc);
    /* Remote: allowed after a tap on the hub, even with confirm=1. */
    TEST_ASSERT_EQUAL(G_Y, hub_api_guard(HUB_API_SHOW, HUB_API_ACT_SHOW_OFF, true, true, HUB_API_FROM_LAN, &hc));
    TEST_ASSERT_TRUE(hc);
    TEST_ASSERT_EQUAL(G_Y, hub_api_guard(HUB_API_SHOW, HUB_API_ACT_SHOW_OFF, true, false, HUB_API_FROM_CABLE, &hc));
    TEST_ASSERT_TRUE(hc);
    /* A remote caller that cannot wait for the hub is refused. */
    TEST_ASSERT_EQUAL(G_S, hub_api_guard(HUB_API_SHOW, HUB_API_ACT_SHOW_OFF, true, false, HUB_API_FROM_LAN, NULL));
    /* Not in show mode: nothing to leave. */
    TEST_ASSERT_EQUAL(G_Y, hub_api_guard(HUB_API_ON_AIR, HUB_API_ACT_SHOW_OFF, false, false, HUB_API_FROM_LAN, &hc));
    TEST_ASSERT_FALSE(hc);
}

/* ------------------------------------------------------------------------- */
/* Routes                                                                     */
/* ------------------------------------------------------------------------- */

static void test_route_check(void)
{
    hub_api_route_t r;
    TEST_ASSERT_EQUAL(G_Y, hub_api_route_check(3, -1, 4, &r));
    TEST_ASSERT_EQUAL_INT(3, r.ch);
    TEST_ASSERT_EQUAL_INT(-1, r.ch2);
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_route_check(4, -1, 4, &r)); /* no USB 5 on the 4-channel card */
    TEST_ASSERT_EQUAL(G_Y, hub_api_route_check(7, 6, 8, &r));
    TEST_ASSERT_EQUAL_INT(7, r.ch);
    TEST_ASSERT_EQUAL_INT(6, r.ch2);
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_route_check(0, 4, 4, &r));
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_route_check(2, 2, 4, &r)); /* a mix needs two channels */
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_route_check(-2, -1, 4, &r));
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_route_check(0, -2, 4, &r));
    TEST_ASSERT_EQUAL(G_Y, hub_api_route_check(8, -1, 9, &r)); /* the 16-channel card's channels (hub16) */
    TEST_ASSERT_EQUAL(G_Y, hub_api_route_check(15, 14, 16, &r));
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_route_check(16, -1, 17, &r)); /* never past ROUTER_MAX_IN_CH_ALL */
    /* Silence drops the second channel, but it must still exist. */
    TEST_ASSERT_EQUAL(G_Y, hub_api_route_check(-1, 2, 4, &r));
    TEST_ASSERT_EQUAL_INT(-1, r.ch);
    TEST_ASSERT_EQUAL_INT(-1, r.ch2);
    TEST_ASSERT_EQUAL(HUB_API_ERR_BAD_ARG, hub_api_route_check(-1, 5, 4, &r));
}

static void test_route_same(void)
{
    TEST_ASSERT_TRUE(hub_api_route_same(R(-1, -1), R(-1, 3)));
    TEST_ASSERT_TRUE(hub_api_route_same(R(2, -1), R(2, -1)));
    TEST_ASSERT_FALSE(hub_api_route_same(R(2, -1), R(3, -1)));
    TEST_ASSERT_FALSE(hub_api_route_same(R(2, -1), R(2, 3)));
    TEST_ASSERT_TRUE(hub_api_route_same(R(2, 3), R(3, 2))); /* (a + b) / 2 == (b + a) / 2 */
    TEST_ASSERT_FALSE(hub_api_route_same(R(2, 3), R(2, 4)));
    TEST_ASSERT_FALSE(hub_api_route_same(R(-1, -1), R(0, -1)));
}

static void test_profile_routes_and_outputs(void)
{
    show_profile_t p = cinema();
    hub_api_route_t r[SHOW_MAX_BROADCASTS];
    hub_api_profile_routes(&p, 4, r);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_EQUAL_INT(i, r[i].ch);
        TEST_ASSERT_EQUAL_INT(-1, r[i].ch2);
        TEST_ASSERT_EQUAL_INT(i, hub_api_output_of(&p, i)); /* A0, A1, B0, B1 */
    }
    /* KIDS off, AD moved to board A slot 1 and EL to board B slot 0. */
    p.bcast[3].enabled = false;
    p.bcast[1].board = 'B';
    p.bcast[1].slot = 0;
    p.bcast[2].board = 'A';
    p.bcast[2].slot = 1;
    hub_api_profile_routes(&p, 4, r);
    TEST_ASSERT_EQUAL_INT(2, hub_api_output_of(&p, 1));
    TEST_ASSERT_EQUAL_INT(1, hub_api_output_of(&p, 2));
    TEST_ASSERT_EQUAL_INT(-1, hub_api_output_of(&p, 3));
    TEST_ASSERT_EQUAL_INT(-1, hub_api_output_of(&p, 4));
    TEST_ASSERT_EQUAL_INT(1, r[1].ch);
    TEST_ASSERT_EQUAL_INT(2, r[2].ch);
    TEST_ASSERT_EQUAL_INT(-1, r[3].ch);
    /* The reverse: which broadcast sits on an output (= broadcast-feed channel). */
    TEST_ASSERT_EQUAL_INT(0, hub_api_broadcast_of_output(&p, 0));
    TEST_ASSERT_EQUAL_INT(2, hub_api_broadcast_of_output(&p, 1));
    TEST_ASSERT_EQUAL_INT(1, hub_api_broadcast_of_output(&p, 2));
    TEST_ASSERT_EQUAL_INT(-1, hub_api_broadcast_of_output(&p, 3)); /* KIDS is off: nothing on B1 */
    TEST_ASSERT_EQUAL_INT(-1, hub_api_broadcast_of_output(&p, -1));
    TEST_ASSERT_EQUAL_INT(-1, hub_api_broadcast_of_output(&p, 4));
    /* A channel the card does not have: the router leaves it out, so it is silent. */
    p = cinema();
    p.bcast[3].usb_channel = 3;
    hub_api_profile_routes(&p, 2, r);
    TEST_ASSERT_EQUAL_INT(1, r[1].ch);
    TEST_ASSERT_EQUAL_INT(-1, r[2].ch);
    TEST_ASSERT_EQUAL_INT(-1, r[3].ch);
}

/* Buses of 4 slots (s31tdm, 2026-10-24): the same map as today for slots 0-1; slots 2-3 only with the TDM router. */
static void test_build_map_slots(void)
{
    show_profile_t p = cinema();
    p.input_channels = 8;
    hub_api_route_t routes[SHOW_MAX_BROADCASTS], again[SHOW_MAX_BROADCASTS];
    hub_api_profile_routes(&p, 8, routes);
    for (uint8_t slots = 2; slots <= 4; slots += 2) {
        hub_api_profile_routes_slots(&p, 8, slots, again);
        TEST_ASSERT_EQUAL_MEMORY(routes, again, sizeof routes);
        router_map_t a, b;
        memset(&a, 0, sizeof a);
        memset(&b, 0, sizeof b);
        routes[1] = R(2, 3);
        TEST_ASSERT_TRUE(hub_api_build_map(&p, 8, routes, &a));
        TEST_ASSERT_TRUE(hub_api_build_map_slots(&p, 8, slots, routes, &b));
        TEST_ASSERT_EQUAL_MEMORY(a.src, b.src, sizeof a.src);
        TEST_ASSERT_EQUAL_MEMORY(a.mix, b.mix, sizeof a.mix);
        TEST_ASSERT_EQUAL_MEMORY(a.src2, b.src2, sizeof a.src2);
        hub_api_profile_routes(&p, 8, routes);
        int bus = -1, slot = -1;
        TEST_ASSERT_TRUE(hub_api_slot_of(&p, 3, slots, &bus, &slot));
        TEST_ASSERT_EQUAL_INT(1, bus);
        TEST_ASSERT_EQUAL_INT(1, slot);
    }
    /* KIDS on board A slot 2: no output on stereo buses (and without the TDM router). */
    p.bcast[3].board = 'A';
    p.bcast[3].slot = 2;
    int bus = -1, slot = -1;
    TEST_ASSERT_FALSE(hub_api_slot_of(&p, 3, 2, &bus, &slot));
    hub_api_profile_routes_slots(&p, 8, 2, routes);
    TEST_ASSERT_EQUAL_INT(-1, routes[3].ch);
#ifdef ROUTER_TDM_SLOTS
    TEST_ASSERT_TRUE(hub_api_slot_of(&p, 3, 4, &bus, &slot));
    TEST_ASSERT_EQUAL_INT(0, bus);
    TEST_ASSERT_EQUAL_INT(2, slot);
    hub_api_profile_routes_slots(&p, 8, 4, routes);
    TEST_ASSERT_EQUAL_INT(p.bcast[3].usb_channel, routes[3].ch);
    routes[3] = R(6, 7);
    router_map_t m;
    TEST_ASSERT_TRUE(hub_api_build_map_slots(&p, 8, 4, routes, &m));
    TEST_ASSERT_TRUE(m.hi_on[0][0]);
    TEST_ASSERT_EQUAL_INT(6, m.hi_src[0][0]);
    TEST_ASSERT_TRUE(m.hi_mix[0][0]);
    TEST_ASSERT_EQUAL_INT(7, m.hi_src2[0][0]);
    TEST_ASSERT_FALSE(m.hi_on[0][1]);
    routes[3] = R(-1, -1);
    TEST_ASSERT_TRUE(hub_api_build_map_slots(&p, 8, 4, routes, &m));
    TEST_ASSERT_FALSE(m.hi_on[0][0]);
#else
    TEST_ASSERT_FALSE(hub_api_slot_of(&p, 3, 4, &bus, &slot)); /* no TDM router in this tree */
#endif
}

static void test_build_map(void)
{
    show_profile_t p = cinema();
    p.input_channels = 8;
    p.bcast[3].enabled = false;
    hub_api_route_t routes[SHOW_MAX_BROADCASTS];
    hub_api_profile_routes(&p, 8, routes);
    routes[0] = R(1, 0);  /* INT: the mix of USB 1+2 */
    routes[1] = R(-1, -1); /* EL: silence */
    routes[2] = R(0, -1);  /* AD: USB 1, which INT also plays */
    routes[3] = R(5, -1);  /* KIDS is disabled: its route is not played */
    router_map_t m;
    TEST_ASSERT_TRUE(hub_api_build_map(&p, 8, routes, &m));
    TEST_ASSERT_EQUAL_INT(1, m.src[0][0]);
    TEST_ASSERT_TRUE(m.mix[0][0]);
    TEST_ASSERT_EQUAL_INT(0, m.src2[0][0]);
    TEST_ASSERT_EQUAL_INT(ROUTER_SILENCE, m.src[0][1]);
    TEST_ASSERT_FALSE(m.mix[0][1]);
    TEST_ASSERT_EQUAL_INT(0, m.src[1][0]);
    TEST_ASSERT_FALSE(m.mix[1][0]);
    TEST_ASSERT_EQUAL_INT(ROUTER_SILENCE, m.src[1][1]);
    for (int b = 0; b < ROUTER_BUSES; b++) {
        for (int s = 0; s < ROUTER_SIDES; s++) {
            TEST_ASSERT_NULL(m.ovr[b][s].gen);
            TEST_ASSERT_NULL(m.ovr[b][s].buf);
        }
    }
    /* The router takes it. */
    static router_t r;
    router_cfg_t cfg;
    router_default_cfg(&cfg, 48000, 8);
    TEST_ASSERT_TRUE(router_init(&r, &cfg));
    TEST_ASSERT_TRUE(router_map_valid(&r, &m));
    /* The profile's own routes give router_map_from_profile()'s map. */
    router_map_t a, b;
    hub_api_profile_routes(&p, 8, routes);
    TEST_ASSERT_TRUE(hub_api_build_map(&p, 8, routes, &a));
    router_map_from_profile(&p, 8, &b);
    TEST_ASSERT_EQUAL_MEMORY(b.src, a.src, sizeof a.src);
    TEST_ASSERT_EQUAL_MEMORY(b.mix, a.mix, sizeof a.mix);
}

static void test_route_texts(void)
{
    char buf[80];
    TEST_ASSERT_EQUAL_STRING("USB 3", hub_api_route_text(R(2, -1), buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("USB 3+4 (mono mix)", hub_api_route_text(R(3, 2), buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("silence", hub_api_route_text(R(-1, -1), buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Cinema EL will carry USB 3+4 (mono mix).",
                             hub_api_route_confirm_text("Cinema EL", R(2, 3), buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Cinema KIDS will be silent.",
                             hub_api_route_confirm_text("Cinema KIDS", R(-1, -1), buf, sizeof buf));
    /* A short buffer is cut, never overrun. */
    char small[8];
    memset(small, 'x', sizeof small);
    hub_api_route_confirm_text("Cinema EL", R(2, 3), small, sizeof small);
    TEST_ASSERT_EQUAL_STRING("Cinema ", small);
}

/* ------------------------------------------------------------------------- */
/* Profiles                                                                   */
/* ------------------------------------------------------------------------- */

static void test_impact(void)
{
    const show_profile_t a = cinema();
    show_profile_t b = a;
    unsigned rs = 99;
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&a, &b, 4, &rs));
    TEST_ASSERT_EQUAL_UINT(0, rs);

    strcpy(b.name, "Hall 2");
    b.mode = SHOW_MODE_SHOW;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_LIVE, hub_api_profile_impact(&a, &b, 4, &rs));
    TEST_ASSERT_EQUAL_UINT(0, rs);

    b = a;
    b.extra_delay_ms = 40;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_AUDIO, hub_api_profile_impact(&a, &b, 4, &rs));

    b = a; /* swap the laptop channels of INT and EL: heard, but no S31 is touched */
    b.bcast[0].usb_channel = 1;
    b.bcast[1].usb_channel = 0;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_AUDIO, hub_api_profile_impact(&a, &b, 4, &rs));
    TEST_ASSERT_EQUAL_UINT(0, rs);

    b = a;
    strcpy(b.bcast[2].program_info, "Audio description");
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_BCAST, hub_api_profile_impact(&a, &b, 4, &rs));
    TEST_ASSERT_EQUAL_UINT(1u << 2, rs);

    b = a; /* KIDS off: it stops */
    b.bcast[3].enabled = false;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_BCAST | HUB_API_IMPACT_AUDIO, hub_api_profile_impact(&a, &b, 4, &rs));
    TEST_ASSERT_EQUAL_UINT(1u << 3, rs);

    b = a;
    b.tx_power_dbm = 5;
    b.bcast[3].enabled = false;
    unsigned imp = hub_api_profile_impact(&a, &b, 4, &rs);
    TEST_ASSERT_TRUE(imp & HUB_API_IMPACT_ALL);
    TEST_ASSERT_EQUAL_UINT(0xFu, rs); /* the three that stay restart, KIDS stops */

    b = a;
    b.mcast.group[1].port = 6000;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_MCAST, hub_api_profile_impact(&a, &b, 4, NULL));

    /* Broadcasts disabled in both: their keys do not matter. */
    show_profile_t c = a, d = a;
    c.bcast[3].enabled = false;
    d.bcast[3].enabled = false;
    strcpy(d.bcast[3].name, "Other name");
    d.bcast[3].usb_channel = 2;
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&c, &d, 4, &rs));

    /* A move to another board or slot restarts it; the route stays. */
    b = a;
    b.bcast[0].board = 'B';
    b.bcast[0].slot = 1;
    b.bcast[3].board = 'A';
    b.bcast[3].slot = 0;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_BCAST, hub_api_profile_impact(&a, &b, 4, &rs));
    TEST_ASSERT_EQUAL_UINT((1u << 0) | (1u << 3), rs);

    /* Only the other card's routes ([routes.<n>ch], Applies "card"): never heard on this card. */
    b = a;
    TEST_ASSERT_TRUE(show_profile_set_other_card(&b, 8));
    b.other.route[0].usb_channel = 7;
    b.other.route[0].mix = false;
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&a, &b, 4, &rs));
    TEST_ASSERT_EQUAL_UINT(0, rs);
}

/* The presentation time T (ADR-0015, added 2026-10-01): Applies `sync`, heard, nothing restarts. */
static void test_impact_sync(void)
{
    const show_profile_t a = cinema();
    show_profile_t b = a;
    unsigned rs = 99;
    b.presentation_ms = 500;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_SYNC, hub_api_profile_impact(&a, &b, 4, &rs));
    TEST_ASSERT_EQUAL_UINT(0, rs);
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_SYNC, hub_api_profile_impact(&b, &a, 4, &rs)); /* back to off */
    show_profile_t c = b;
    c.presentation_ms = 650;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_SYNC, hub_api_profile_impact(&b, &c, 4, NULL));
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&b, &b, 4, NULL));
    TEST_ASSERT_TRUE(HUB_API_IMPACT_HEARD & HUB_API_IMPACT_SYNC);

    /* with T on extra_delay_ms is 0 (show_profile_validate): T off -> on while extra_delay_ms goes to 0 */
    show_profile_t d = a;
    d.extra_delay_ms = 40;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_SYNC | HUB_API_IMPACT_AUDIO, hub_api_profile_impact(&d, &b, 4, NULL));
    c = b;
    c.tx_power_dbm = 4;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_SYNC | HUB_API_IMPACT_ALL, hub_api_profile_impact(&a, &c, 4, &rs));
    TEST_ASSERT_EQUAL_UINT(0xFu, rs);

    /* the guard of a reload that moves T: as audio, confirm on air, refused in show mode */
    bool hc = true;
    const bool heard = (HUB_API_IMPACT_SYNC & HUB_API_IMPACT_HEARD) != 0;
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_guard(HUB_API_SETUP, HUB_API_ACT_PROFILE_LOAD, heard, false,
                                                    HUB_API_FROM_LAN, &hc));
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_CONFIRM_REQUIRED, hub_api_guard(HUB_API_ON_AIR, HUB_API_ACT_PROFILE_LOAD, heard,
                                                                      false, HUB_API_FROM_LAN, &hc));
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_guard(HUB_API_ON_AIR, HUB_API_ACT_PROFILE_LOAD, heard, true,
                                                    HUB_API_FROM_LAN, &hc));
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_SHOW_MODE, hub_api_guard(HUB_API_SHOW, HUB_API_ACT_PROFILE_LOAD, heard, true,
                                                               HUB_API_FROM_LAN, &hc));
}

static void test_impact_texts(void)
{
    const show_profile_t p = cinema();
    char buf[160];
    TEST_ASSERT_EQUAL_STRING("audio,bcast", hub_api_impact_names(HUB_API_IMPACT_AUDIO | HUB_API_IMPACT_BCAST, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("live,audio,bcast,all,mcast", hub_api_impact_names(0x1Fu, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("", hub_api_impact_names(0, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying restarts Cinema INT and Cinema EL: their listeners lose sound for a few seconds.",
                             hub_api_impact_confirm_text(&p, HUB_API_IMPACT_BCAST, 0x3u, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying restarts Cinema INT, Cinema AD and Cinema KIDS: their listeners lose sound for a few seconds.",
                             hub_api_impact_confirm_text(&p, HUB_API_IMPACT_ALL, 0xDu, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying restarts Cinema KIDS: their listeners lose sound for a few seconds.",
                             hub_api_impact_confirm_text(&p, HUB_API_IMPACT_BCAST, 0x8u, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying changes what the broadcasts carry.",
                             hub_api_impact_confirm_text(&p, HUB_API_IMPACT_AUDIO | HUB_API_IMPACT_MCAST, 0, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying changes the phone streams (from the next start).",
                             hub_api_impact_confirm_text(&p, HUB_API_IMPACT_MCAST, 0, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("", hub_api_impact_confirm_text(&p, HUB_API_IMPACT_LIVE, 0, buf, sizeof buf));

    /* sync (2026-10-01): after the restarts, before audio and mcast */
    TEST_ASSERT_EQUAL_STRING("live,audio,bcast,all,mcast,sync", hub_api_impact_names(0x3Fu, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("sync", hub_api_impact_names(HUB_API_IMPACT_SYNC, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying moves the presentation time: every listener's sound jumps, and the sound is off "
                             "the picture until the show runner starts again.",
                             hub_api_impact_confirm_text(&p, HUB_API_IMPACT_SYNC, 0, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING(HUB_API_SYNC_CONFIRM_TEXT,
                             hub_api_impact_confirm_text(&p, HUB_API_IMPACT_SYNC | HUB_API_IMPACT_AUDIO | HUB_API_IMPACT_MCAST,
                                                         0, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying restarts Cinema KIDS: their listeners lose sound for a few seconds.",
                             hub_api_impact_confirm_text(&p, HUB_API_IMPACT_BCAST | HUB_API_IMPACT_SYNC, 0x8u, buf, sizeof buf));
}

/* Phone-only streams (ADR-0019, added 2026-10-05): Applies `phone`, heard, no S31 restarts. */
static show_profile_t mono8_two_phones(void)
{
    show_profile_t p;
    show_profile_default_mono8(&p, "Cinema");
    p.phone[0].enabled = true;
    strcpy(p.phone[0].name, "Cinema CLEAR");
    strcpy(p.phone[0].lang, "ell");
    p.phone[2].enabled = true;
    strcpy(p.phone[2].name, "Cinema FR");
    strcpy(p.phone[2].lang, "fra");
    return p;
}

static void test_impact_phone(void)
{
    const show_profile_t a = mono8_two_phones();
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&a, err, sizeof err), err);
    show_profile_t b = a;
    unsigned rs = 99;
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&a, &b, 8, &rs));
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_phone_changes(&a, &b));

    /* a rename, a new language, a new program info: phone only, nothing restarts */
    strcpy(b.phone[0].name, "Cinema HI");
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_PHONE, hub_api_profile_impact(&a, &b, 8, &rs));
    TEST_ASSERT_EQUAL_UINT(0, rs);
    TEST_ASSERT_EQUAL_UINT(1u << 0, hub_api_profile_phone_changes(&a, &b));
    strcpy(b.phone[2].program_info, "Version franÃ§aise");
    strcpy(b.phone[2].lang, "fre");
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_PHONE, hub_api_profile_impact(&a, &b, 8, &rs));
    TEST_ASSERT_EQUAL_UINT((1u << 0) | (1u << 2), hub_api_profile_phone_changes(&a, &b));
    TEST_ASSERT_TRUE(HUB_API_IMPACT_HEARD & HUB_API_IMPACT_PHONE);

    /* switched on or off: phone, not a route change */
    b = a;
    b.phone[1].enabled = true;
    strcpy(b.phone[1].name, "Cinema EASY");
    strcpy(b.phone[1].lang, "ell");
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_PHONE, hub_api_profile_impact(&a, &b, 8, &rs));
    TEST_ASSERT_EQUAL_UINT(1u << 1, hub_api_profile_phone_changes(&a, &b));
    TEST_ASSERT_EQUAL_UINT(1u << 1, hub_api_profile_phone_changes(&b, &a));

    /* the route of an enabled one: audio; a route of one that stays off: nothing */
    b = a;
    b.phone[0].mix = true;
    b.phone[0].mix_with = 5;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_AUDIO, hub_api_profile_impact(&a, &b, 8, &rs));
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_phone_changes(&a, &b));
    b = a;
    b.phone[3].usb_channel = 2;
    strcpy(b.phone[3].name, "Draft name");
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&a, &b, 8, &rs));

    /* group.pN: mcast; an all-zero group is the default one */
    b = a;
    b.phone[0].group.port = 6000;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_MCAST, hub_api_profile_impact(&a, &b, 8, NULL));
    b = a;
    memset(&b.phone[2].group, 0, sizeof b.phone[2].group);
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&a, &b, 8, NULL));
    const show_mcast_group_t g = hub_api_phone_group(&b, 2);
    TEST_ASSERT_EQUAL_UINT8(239, g.ip[0]);
    TEST_ASSERT_EQUAL_UINT8(7, g.ip[3]);
    TEST_ASSERT_EQUAL_UINT16(5016, g.port);
    TEST_ASSERT_EQUAL_UINT16(5020, hub_api_phone_group(&b, 4).port); /* [phone.5] since 2026-10-07 */
    TEST_ASSERT_EQUAL_UINT16(0, hub_api_phone_group(&b, SHOW_MAX_PHONE_STREAMS_ALL).port);

    /* broadcasts and phone streams together: the restarts come first in the question */
    b = a;
    strcpy(b.bcast[1].name, "Cinema GR");
    strcpy(b.phone[0].name, "Cinema HI");
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_BCAST | HUB_API_IMPACT_PHONE, hub_api_profile_impact(&a, &b, 8, &rs));
    TEST_ASSERT_EQUAL_UINT(1u << 1, rs);

    /* the other card's phone routes are never heard (Applies `card`) */
    b = a;
    TEST_ASSERT_TRUE(show_profile_set_other_card(&b, 4));
    b.other_phone[0].usb_channel = 3;
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&a, &b, 8, &rs));

    /* in use: any stream enabled or with a text */
    show_profile_t c;
    show_profile_default_mono8(&c, "Cinema");
    TEST_ASSERT_FALSE(hub_api_phone_streams_in_use(&c));
    strcpy(c.phone[3].program_info, "later");
    TEST_ASSERT_TRUE(hub_api_phone_streams_in_use(&c));
    TEST_ASSERT_TRUE(hub_api_phone_streams_in_use(&a));
    show_profile_t z;
    memset(&z, 0, sizeof z); /* a caller that zero-fills: no phone streams */
    TEST_ASSERT_FALSE(hub_api_phone_streams_in_use(&z));

    /* the guard: as every heard change */
    bool hc = true;
    TEST_ASSERT_EQUAL_INT(HUB_API_OK, hub_api_guard(HUB_API_SETUP, HUB_API_ACT_PROFILE_LOAD, true, false,
                                                    HUB_API_FROM_LAN, &hc));
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_CONFIRM_REQUIRED, hub_api_guard(HUB_API_ON_AIR, HUB_API_ACT_PROFILE_LOAD, true,
                                                                      false, HUB_API_FROM_LAN, &hc));
    TEST_ASSERT_EQUAL_INT(HUB_API_ERR_SHOW_MODE, hub_api_guard(HUB_API_SHOW, HUB_API_ACT_PROFILE_LOAD, true, true,
                                                               HUB_API_FROM_LAN, &hc));
}

static void test_phone_texts(void)
{
    const show_profile_t p = mono8_two_phones();
    char buf[256];
    TEST_ASSERT_EQUAL_STRING("live,audio,bcast,all,mcast,sync,phone", hub_api_impact_names(0x7Fu, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("phone", hub_api_impact_names(HUB_API_IMPACT_PHONE, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("live,audio,bcast,all,mcast,sync,phone,encode", hub_api_impact_names(0xFFu, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("encode", hub_api_impact_names(HUB_API_IMPACT_ENCODE, buf, sizeof buf));
    TEST_ASSERT_TRUE((HUB_API_IMPACT_HEARD & HUB_API_IMPACT_ENCODE) != 0);
    TEST_ASSERT_EQUAL_STRING(HUB_API_ENCODE_CONFIRM_TEXT,
                             hub_api_impact_confirm_text(&p, HUB_API_IMPACT_ENCODE, 0, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying updates the phone-only streams: no Auracast broadcast restarts; phones playing "
                             "a stream that is switched off lose it.",
                             hub_api_impact_confirm_text(&p, HUB_API_IMPACT_PHONE, 0, buf, sizeof buf));
    /* the first that applies: restarts, sync, audio, mcast come before phone */
    TEST_ASSERT_EQUAL_STRING("Applying changes what the broadcasts carry.",
                             hub_api_impact_confirm_text(&p, HUB_API_IMPACT_AUDIO | HUB_API_IMPACT_PHONE, 0, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying restarts Cinema EL: their listeners lose sound for a few seconds.",
                             hub_api_impact_confirm_text(&p, HUB_API_IMPACT_BCAST | HUB_API_IMPACT_PHONE, 0x2u, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying updates Cinema CLEAR on the phones: no Auracast broadcast restarts; phones "
                             "playing a stream that is switched off lose it.",
                             hub_api_phone_confirm_text(&p, 0x1u, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Applying updates Cinema CLEAR, phone stream 2 and Cinema FR on the phones: no Auracast "
                             "broadcast restarts; phones playing a stream that is switched off lose it.",
                             hub_api_phone_confirm_text(&p, 0x7u, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING(HUB_API_PHONE_CONFIRM_TEXT, hub_api_phone_confirm_text(&p, 0, buf, sizeof buf));
    /* four names at their longest still fit hub_ctl_result_t.confirm_text (256 bytes) */
    show_profile_t l = p;
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        memset(l.phone[i].name, 'N', 32);
        l.phone[i].name[32] = '\0';
    }
    hub_api_phone_confirm_text(&l, 0xFu, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING(" lose it.", buf + strlen(buf) - 9);
    TEST_ASSERT_EQUAL_STRING("off", hub_api_phone_air_name(HUB_API_PHONE_OFF));
    TEST_ASSERT_EQUAL_STRING("waiting", hub_api_phone_air_name(HUB_API_PHONE_WAITING));
    TEST_ASSERT_EQUAL_STRING("on_air", hub_api_phone_air_name(HUB_API_PHONE_ON_AIR));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_phone_air_name((hub_api_phone_air_t)7));
}

/* Names between films in show mode (U16, 2026-10-05): names only, no film playing, the USB input quiet. */
static hub_api_show_names_t show_check_state(const show_profile_t *a, const show_profile_t *b, int state,
                                             int32_t countdown_ms, uint64_t quiet_ms)
{
    static hub_api_np_t np;
    hub_api_np_init(&np);
    if (state >= 0) {
        hub_api_np_report_t r;
        memset(&r, 0, sizeof r);
        r.state = (uint8_t)state;
        r.running = state == HUB_API_NP_PLAYING;
        r.countdown_ms = countdown_ms;
        uint32_t retry;
        TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_np_report(&np, "lan 10.0.0.2 player/1", &r, 1000, NULL, &retry, NULL));
    }
    return hub_api_show_names_check(a, b, 8, &np, 1000, quiet_ms);
}

static void test_show_names(void)
{
    const show_profile_t a = mono8_two_phones();
    show_profile_t b = a;
    strcpy(b.bcast[1].name, "Cinema GR");
    strcpy(b.bcast[1].lang, "eng");
    strcpy(b.bcast[2].program_info, "Audio description");
    strcpy(b.phone[0].name, "Cinema HI");
    TEST_ASSERT_TRUE(hub_api_profile_names_only(&a, &b, 8));
    TEST_ASSERT_TRUE(hub_api_profile_names_only(&a, &a, 8));

    /* anything else is more than names: a route, a stream on or off, the show's name, mode, T, a group */
    show_profile_t c = b;
    c.bcast[0].usb_channel = 5;
    TEST_ASSERT_FALSE(hub_api_profile_names_only(&a, &c, 8));
    c = b;
    c.phone[1].enabled = true;
    strcpy(c.phone[1].name, "Cinema EASY");
    strcpy(c.phone[1].lang, "ell");
    TEST_ASSERT_FALSE(hub_api_profile_names_only(&a, &c, 8));
    c = b;
    c.bcast[3].enabled = false;
    TEST_ASSERT_FALSE(hub_api_profile_names_only(&a, &c, 8));
    c = b;
    strcpy(c.name, "Hall 2");
    TEST_ASSERT_FALSE(hub_api_profile_names_only(&a, &c, 8));
    c = b; /* the file's mode is not taken in show mode (the hub keeps the live one): not a change */
    c.mode = SHOW_MODE_SHOW;
    TEST_ASSERT_TRUE(hub_api_profile_names_only(&a, &c, 8));
    c = b;
    c.presentation_ms = 500;
    TEST_ASSERT_FALSE(hub_api_profile_names_only(&a, &c, 8));
    c = b;
    strcpy(c.bcast[0].preset, "48_2_2");
    TEST_ASSERT_FALSE(hub_api_profile_names_only(&a, &c, 8));
    c = b;
    c.phone[0].group.port = 6000;
    TEST_ASSERT_FALSE(hub_api_profile_names_only(&a, &c, 8));
    /* ... but the other card's routes are never heard */
    c = b;
    TEST_ASSERT_TRUE(show_profile_set_other_card(&c, 4));
    TEST_ASSERT_TRUE(hub_api_profile_names_only(&a, &c, 8));

    /* the player's report: none, off, stopped, holding, armed >= 10 s allow; playing, paused, blackout,
     * armed < 10 s (or late) refuse */
    const uint64_t quiet = HUB_API_SHOW_QUIET_MS;
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_OK, show_check_state(&a, &b, -1, 0, quiet));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_OK, show_check_state(&a, &b, HUB_API_NP_STOPPED, 0, quiet));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_OK, show_check_state(&a, &b, HUB_API_NP_HOLDING, 0, quiet));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_OK, show_check_state(&a, &b, HUB_API_NP_ARMED, 60000, quiet));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_OK, show_check_state(&a, &b, HUB_API_NP_ARMED, 10000, quiet));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_FILM, show_check_state(&a, &b, HUB_API_NP_ARMED, 9999, quiet));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_FILM, show_check_state(&a, &b, HUB_API_NP_ARMED, -500, quiet));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_FILM, show_check_state(&a, &b, HUB_API_NP_PLAYING, 0, quiet));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_FILM, show_check_state(&a, &b, HUB_API_NP_PAUSED, 0, quiet));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_FILM, show_check_state(&a, &b, HUB_API_NP_BLACKOUT, 0, quiet));
    /* the USB input: 2 s of silence */
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_SOUND, show_check_state(&a, &b, HUB_API_NP_STOPPED, 0, quiet - 1));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_SOUND, show_check_state(&a, &b, -1, 0, 0));
    /* the first rule that fails */
    c = b;
    c.bcast[0].usb_channel = 5;
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_NOT_ONLY, show_check_state(&a, &c, HUB_API_NP_PLAYING, 0, 0));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_FILM, show_check_state(&a, &b, HUB_API_NP_PLAYING, 0, 0));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_OK, hub_api_show_names_check(&a, &b, 8, NULL, 0, quiet));

    /* the quiet tracker and what counts as sound */
    hub_api_quiet_t q = {0};
    TEST_ASSERT_EQUAL_UINT64(5000, hub_api_quiet_ms(&q, 5000)); /* none since the start */
    hub_api_quiet_feed(&q, 6000, false);
    TEST_ASSERT_EQUAL_UINT64(6500, hub_api_quiet_ms(&q, 6500));
    hub_api_quiet_feed(&q, 7000, true);
    TEST_ASSERT_EQUAL_UINT64(0, hub_api_quiet_ms(&q, 7000));
    hub_api_quiet_feed(&q, 7500, false);
    TEST_ASSERT_EQUAL_UINT64(1500, hub_api_quiet_ms(&q, 8500));
    const float levels[4] = {-120.0f, -75.0f, -60.5f, -61.0f};
    TEST_ASSERT_FALSE(hub_api_usb_sound(true, levels, 4));
    const float loud[4] = {-120.0f, -60.0f, -120.0f, -120.0f};
    TEST_ASSERT_TRUE(hub_api_usb_sound(true, loud, 4));
    TEST_ASSERT_FALSE(hub_api_usb_sound(false, loud, 4)); /* no stream: silence */
    TEST_ASSERT_FALSE(hub_api_usb_sound(true, loud, 1));

    /* the answer's rule and message (under hub_ctl_result_t.message's 128 bytes) */
    TEST_ASSERT_EQUAL_STRING("names_only", hub_api_show_names_rule(HUB_API_SHOW_NAMES_NOT_ONLY));
    TEST_ASSERT_EQUAL_STRING("film", hub_api_show_names_rule(HUB_API_SHOW_NAMES_FILM));
    TEST_ASSERT_EQUAL_STRING("sound", hub_api_show_names_rule(HUB_API_SHOW_NAMES_SOUND));
    TEST_ASSERT_EQUAL_STRING("", hub_api_show_names_rule(HUB_API_SHOW_NAMES_OK));
    TEST_ASSERT_EQUAL_STRING("", hub_api_show_names_text(HUB_API_SHOW_NAMES_OK));
    for (int r = HUB_API_SHOW_NAMES_NOT_ONLY; r <= HUB_API_SHOW_NAMES_SOUND; r++) {
        const char *t = hub_api_show_names_text((hub_api_show_names_t)r);
        TEST_ASSERT_TRUE(strncmp(t, "Show mode is on: ", 17) == 0 && strlen(t) < 128);
    }
}

/* The plan rule in show mode (ADR-0025, 2026-10-06): names, and the phone-only streams on or off. */
static void test_show_plan(void)
{
    const show_profile_t a = mono8_two_phones(); /* phone 1 and 3 on, 2 and 4 off */
    show_profile_t b = a;
    TEST_ASSERT_TRUE(hub_api_profile_plan_only(&a, &a, 8));
    TEST_ASSERT_EQUAL_STRING("names", hub_api_show_taken_rule(&a, &a, 8));

    /* the next film: stream 3 off, stream 2 on with its name and a new route (it starts: its route comes with
     * it), stream 1 renamed */
    b.phone[2].enabled = false;
    b.phone[1].enabled = true;
    strcpy(b.phone[1].name, "Cinema EASY");
    strcpy(b.phone[1].lang, "ell");
    b.phone[1].usb_channel = 7;
    strcpy(b.phone[0].name, "Cinema HI");
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&b, err, sizeof err), err);
    TEST_ASSERT_FALSE(hub_api_profile_names_only(&a, &b, 8));
    TEST_ASSERT_TRUE(hub_api_profile_plan_only(&a, &b, 8));
    TEST_ASSERT_EQUAL_STRING("plan", hub_api_show_taken_rule(&a, &b, 8));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_OK, show_check_state(&a, &b, HUB_API_NP_STOPPED, 0, HUB_API_SHOW_QUIET_MS));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_FILM, show_check_state(&a, &b, HUB_API_NP_PLAYING, 0, 0));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_SOUND, show_check_state(&a, &b, -1, 0, 0));
    /* every phone stream off, then the same back */
    show_profile_t c = a;
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS; i++) {
        c.phone[i].enabled = false;
    }
    TEST_ASSERT_TRUE(hub_api_profile_plan_only(&a, &c, 8));
    TEST_ASSERT_TRUE(hub_api_profile_plan_only(&c, &a, 8));

    /* still more than the plan: a broadcast off, the route of a stream that stays on, a group of a stream
     * on before or after, T, a broadcast's route */
    c = b;
    c.bcast[3].enabled = false;
    TEST_ASSERT_FALSE(hub_api_profile_plan_only(&a, &c, 8));
    TEST_ASSERT_EQUAL_INT(HUB_API_SHOW_NAMES_NOT_ONLY,
                          show_check_state(&a, &c, HUB_API_NP_STOPPED, 0, HUB_API_SHOW_QUIET_MS));
    c = b;
    c.phone[0].usb_channel = 6; /* stream 1 stays on */
    c.phone[1].usb_channel = 5;
    TEST_ASSERT_FALSE(hub_api_profile_plan_only(&a, &c, 8));
    c = b;
    c.phone[1].group.ip[0] = 239;
    c.phone[1].group.ip[1] = 255;
    c.phone[1].group.ip[2] = 10;
    c.phone[1].group.ip[3] = 66;
    c.phone[1].group.port = 5066; /* stream 2 starts on another group */
    TEST_ASSERT_FALSE(hub_api_profile_plan_only(&a, &c, 8));
    c = b;
    c.phone[2].group = c.phone[1].group; /* stream 3 stops, and its group moves: still refused */
    c.phone[2].group.port = 6000;
    TEST_ASSERT_FALSE(hub_api_profile_plan_only(&a, &c, 8));
    c = b;
    c.presentation_ms = 500;
    TEST_ASSERT_FALSE(hub_api_profile_plan_only(&a, &c, 8));
    c = b;
    c.bcast[0].usb_channel = 5;
    TEST_ASSERT_FALSE(hub_api_profile_plan_only(&a, &c, 8));
    /* a stream off before and after changes nothing that is heard, whatever its keys */
    c = b;
    c.phone[3].usb_channel = 2;
    c.phone[3].group.port = 6002;
    TEST_ASSERT_TRUE(hub_api_profile_plan_only(&a, &c, 8));
    /* the refusal's message stays as it was (2026-10-05): clients show it as sent */
    TEST_ASSERT_EQUAL_STRING("Show mode is on: only names, languages and program info can change; leave show mode first.",
                             hub_api_show_names_text(HUB_API_SHOW_NAMES_NOT_ONLY));
#ifdef SHOW_HUB_ENCODE_MAX /* contract/show-profile-plan: the plan keys and ui_lang */
    c = a;
    c.mcast_hub_encode_max = 8;
    c.mcast_quality_kbps = 96;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_ENCODE, hub_api_profile_impact(&a, &c, 8, NULL));
    TEST_ASSERT_FALSE(hub_api_profile_names_only(&a, &c, 8));
    TEST_ASSERT_TRUE(hub_api_profile_plan_only(&a, &c, 8));
    TEST_ASSERT_EQUAL_STRING("plan", hub_api_show_taken_rule(&a, &c, 8));
    c = a;
    strcpy(c.ui_lang, "pt-BR");
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_LIVE, hub_api_profile_impact(&a, &c, 8, NULL));
    TEST_ASSERT_TRUE(hub_api_profile_names_only(&a, &c, 8));
    TEST_ASSERT_EQUAL_STRING("names", hub_api_show_taken_rule(&a, &c, 8));
#endif
}

/* The laptop input, each stream's source and health, and the plan summary (ADR-0023, ADR-0025). */
static void test_plan_status(void)
{
    TEST_ASSERT_EQUAL_STRING("off", hub_api_stream_source_name(HUB_API_SOURCE_OFF));
    TEST_ASSERT_EQUAL_STRING("hub", hub_api_stream_source_name(HUB_API_SOURCE_HUB));
    TEST_ASSERT_EQUAL_STRING("laptop", hub_api_stream_source_name(HUB_API_SOURCE_LAPTOP));
    TEST_ASSERT_EQUAL_STRING("none", hub_api_stream_source_name(HUB_API_SOURCE_NONE));
    TEST_ASSERT_EQUAL_STRING("encoder", hub_api_stream_source_name(HUB_API_SOURCE_ENCODER));
    TEST_ASSERT_EQUAL_INT(4, HUB_API_SOURCE_ENCODER); /* = net_proto's NP_LAPTOP_SRC_ENCODER */
    TEST_ASSERT_EQUAL_STRING("?", hub_api_stream_source_name(5));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_stream_source_name(-1));
    const char *health[] = {"ok", "waiting", "late", "missing", "unmapped", "overload"};
    for (int i = 0; i < 6; i++) {
        TEST_ASSERT_EQUAL_STRING(health[i], hub_api_stream_health_name(i));
    }
    TEST_ASSERT_EQUAL_STRING("?", hub_api_stream_health_name(6));
    TEST_ASSERT_EQUAL_INT(HUB_API_LAPTOP_OFF, hub_api_laptop_state(false, true, true));
    TEST_ASSERT_EQUAL_INT(HUB_API_LAPTOP_WAITING, hub_api_laptop_state(true, false, true));
    TEST_ASSERT_EQUAL_INT(HUB_API_LAPTOP_UNMAPPED, hub_api_laptop_state(true, true, false));
    TEST_ASSERT_EQUAL_INT(HUB_API_LAPTOP_OK, hub_api_laptop_state(true, true, true));
    TEST_ASSERT_EQUAL_STRING("off", hub_api_laptop_state_name(HUB_API_LAPTOP_OFF));
    TEST_ASSERT_EQUAL_STRING("waiting", hub_api_laptop_state_name(HUB_API_LAPTOP_WAITING));
    TEST_ASSERT_EQUAL_STRING("unmapped", hub_api_laptop_state_name(HUB_API_LAPTOP_UNMAPPED));
    TEST_ASSERT_EQUAL_STRING("ok", hub_api_laptop_state_name(HUB_API_LAPTOP_OK));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_laptop_state_name(4));
    TEST_ASSERT_EQUAL_STRING("build", hub_api_plan_reason_name(HUB_API_PLAN_BUILD));
    TEST_ASSERT_EQUAL_STRING("cpu", hub_api_plan_reason_name(HUB_API_PLAN_CPU));
    TEST_ASSERT_EQUAL_STRING("airtime", hub_api_plan_reason_name(HUB_API_PLAN_AIRTIME));
    TEST_ASSERT_EQUAL_STRING("forced", hub_api_plan_reason_name(HUB_API_PLAN_FORCED));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_plan_reason_name(4));
    TEST_ASSERT_EQUAL_STRING("auto", hub_api_plan_quality_name(0));
    TEST_ASSERT_EQUAL_STRING("64", hub_api_plan_quality_name(64));
    TEST_ASSERT_EQUAL_STRING("96", hub_api_plan_quality_name(96));
    TEST_ASSERT_EQUAL_STRING("128", hub_api_plan_quality_name(128));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_plan_quality_name(80));

    /* the key: 32 lowercase hex digits, bytes in order (the vectors' key 00..0f) */
    uint8_t key[16];
    for (int i = 0; i < 16; i++) {
        key[i] = (uint8_t)(i == 15 ? 0xAF : i);
    }
    char hex[33];
    TEST_ASSERT_EQUAL_STRING("000102030405060708090a0b0c0d0eaf", hub_api_laptop_key_hex(key, hex));

    /* the counts from the sources: 8 streams, K 4, 5..7 from the laptop, 8 quiet */
    hub_api_stream_src_t src[HUB_API_STREAMS];
    memset(src, 0, sizeof src);
    TEST_ASSERT_TRUE(HUB_API_STREAMS >= 8);
    for (int i = 0; i < 4; i++) {
        src[i].source = HUB_API_SOURCE_HUB;
    }
    src[4].source = src[5].source = src[6].source = HUB_API_SOURCE_LAPTOP;
    src[7] = (hub_api_stream_src_t){HUB_API_SOURCE_NONE, HUB_API_HEALTH_MISSING};
    hub_api_plan_t plan = {.bitrate_kbps = 128, .complexity = 2, .reason = HUB_API_PLAN_CPU};
    hub_api_plan_count(src, HUB_API_STREAMS, &plan);
    TEST_ASSERT_EQUAL_UINT(8, plan.streams);
    TEST_ASSERT_EQUAL_UINT(4, plan.hub_encoded);
    TEST_ASSERT_EQUAL_UINT(3, plan.laptop_encoded);
    TEST_ASSERT_EQUAL_UINT(1, plan.quiet);
    TEST_ASSERT_EQUAL_UINT(128, plan.bitrate_kbps); /* untouched */
    char buf[128];
    TEST_ASSERT_EQUAL_STRING("8 phone streams - 128 kbit/s (by stream count); 4 by the hub, 3 by the laptop, 1 quiet: "
                             "no laptop frames.",
                             hub_api_plan_text(&plan, buf, sizeof buf));
    plan.laptop_encoded = 5;
    plan.quiet = 0;
    plan.streams = 9;
    plan.bitrate_kbps = 64;
    plan.reason = HUB_API_PLAN_AIRTIME;
    TEST_ASSERT_EQUAL_STRING("9 phone streams - 64 kbit/s (airtime guard); 4 by the hub, 5 by the laptop.",
                             hub_api_plan_text(&plan, buf, sizeof buf));
    plan = (hub_api_plan_t){.streams = 1, .hub_encoded = 1, .bitrate_kbps = 96, .reason = HUB_API_PLAN_FORCED};
    TEST_ASSERT_EQUAL_STRING("1 phone stream - 96 kbit/s (set in the profile).", hub_api_plan_text(&plan, buf, sizeof buf));
    plan = (hub_api_plan_t){.streams = 4, .hub_encoded = 4, .bitrate_kbps = 64, .reason = HUB_API_PLAN_BUILD};
    TEST_ASSERT_EQUAL_STRING("4 phone streams - 64 kbit/s (this firmware's fixed rate).",
                             hub_api_plan_text(&plan, buf, sizeof buf));
    plan = (hub_api_plan_t){0};
    TEST_ASSERT_EQUAL_STRING("No phone streams.", hub_api_plan_text(&plan, buf, sizeof buf));
    /* the longest line fits 128 bytes */
    plan = (hub_api_plan_t){.streams = 16, .hub_encoded = 8, .laptop_encoded = 4, .quiet = 4, .bitrate_kbps = 128,
                            .reason = HUB_API_PLAN_BUILD};
    TEST_ASSERT_TRUE(strlen(hub_api_plan_text(&plan, buf, sizeof buf)) < sizeof buf - 1);
    TEST_ASSERT_EQUAL_STRING(".", buf + strlen(buf) - 1);

    /* the encoder card's streams (2026-10-25, bench: "streams 0, No phone streams" with 16 card streams) */
    hub_api_stream_src_t all[HUB_API_STREAMS_ALL];
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
        all[i] = (hub_api_stream_src_t){HUB_API_SOURCE_ENCODER, HUB_API_HEALTH_OK};
    }
    plan = (hub_api_plan_t){.bitrate_kbps = 64, .reason = HUB_API_PLAN_CPU};
    hub_api_plan_card_t card = {.card_encoded = 3, .card_kbps = 128, .air_rate_mbps = 6,
                                .air_permille = 354, .air_over = true, .air_since_ms = 12345};
    hub_api_plan_count(all, HUB_API_STREAMS_ALL, &plan); /* the old count: card streams are in streams */
    TEST_ASSERT_EQUAL_UINT(16, plan.streams);
    TEST_ASSERT_EQUAL_UINT(0, plan.hub_encoded + plan.laptop_encoded + plan.quiet);
    hub_api_plan_count_card(all, HUB_API_STREAMS_ALL, &plan, &card);
    TEST_ASSERT_EQUAL_UINT(16, plan.streams);
    TEST_ASSERT_EQUAL_UINT(16, card.card_encoded); /* reset and counted */
    TEST_ASSERT_EQUAL_UINT(0, plan.hub_encoded + plan.laptop_encoded + plan.quiet);
    TEST_ASSERT_EQUAL_UINT(128, card.card_kbps); /* untouched */
    TEST_ASSERT_EQUAL_UINT(6, card.air_rate_mbps);
    TEST_ASSERT_EQUAL_UINT(354, card.air_permille); /* the guard's fields (2026-10-26): untouched by the count, */
    TEST_ASSERT_TRUE(card.air_over);
    TEST_ASSERT_EQUAL_UINT32(12345, card.air_since_ms);
    TEST_ASSERT_EQUAL_UINT(0, (hub_api_plan_card_t){0}.air_permille); /* and 0 = not reported by default */
    TEST_ASSERT_EQUAL_STRING("16 phone streams - 128 kbit/s (by stream count); 16 by the encoder card.", /* not in the line */
                             hub_api_plan_text_card(&plan, &card, buf, sizeof buf));
    card.card_kbps = 0; /* not reported: the hub's field */
    TEST_ASSERT_EQUAL_STRING("16 phone streams - 64 kbit/s (by stream count); 16 by the encoder card.",
                             hub_api_plan_text_card(&plan, &card, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("16 phone streams - 64 kbit/s (by stream count).", /* without the card: as hub_api_plan_text */
                             hub_api_plan_text(&plan, buf, sizeof buf));
    card.card_kbps = 96;
    plan.reason = HUB_API_PLAN_AIRTIME;
    for (int i = 0; i < 8; i++) {
        all[i].source = HUB_API_SOURCE_HUB; /* eight by the hub: its bitrate */
    }
    hub_api_plan_count_card(all, HUB_API_STREAMS_ALL, &plan, &card);
    TEST_ASSERT_EQUAL_STRING("16 phone streams - 64 kbit/s (airtime guard); 8 by the hub, 8 by the encoder card.",
                             hub_api_plan_text_card(&plan, &card, buf, sizeof buf));
    all[8].source = HUB_API_SOURCE_NONE;
    all[9].source = HUB_API_SOURCE_LAPTOP;
    hub_api_plan_count_card(all, HUB_API_STREAMS_ALL, &plan, &card);
    TEST_ASSERT_EQUAL_UINT(16, plan.streams);
    TEST_ASSERT_EQUAL_UINT(6, card.card_encoded);
    char wide[160];
    TEST_ASSERT_EQUAL_STRING("16 phone streams - 64 kbit/s (airtime guard); 8 by the hub, 1 by the laptop, 6 by the "
                             "encoder card, 1 quiet: no laptop frames.",
                             hub_api_plan_text_card(&plan, &card, wide, sizeof wide));
    plan.reason = HUB_API_PLAN_BUILD; /* the longest reason: all four kinds are 139 bytes, a 128 byte buffer cuts it */
    TEST_ASSERT_EQUAL_UINT(139, strlen(hub_api_plan_text_card(&plan, &card, wide, sizeof wide)));
    TEST_ASSERT_EQUAL_UINT(127, strlen(hub_api_plan_text_card(&plan, &card, buf, sizeof buf)));
    TEST_ASSERT_EQUAL_STRING(".", wide + strlen(wide) - 1);
    /* the laptop and the card, no hub stream: the card's bitrate, the kinds in order */
    plan = (hub_api_plan_t){.streams = 12, .laptop_encoded = 4, .bitrate_kbps = 128, .reason = HUB_API_PLAN_CPU};
    card = (hub_api_plan_card_t){.card_encoded = 8, .card_kbps = 96};
    TEST_ASSERT_EQUAL_STRING("12 phone streams - 96 kbit/s (by stream count); 4 by the laptop, 8 by the encoder card.",
                             hub_api_plan_text_card(&plan, &card, buf, sizeof buf));
    /* a hub with no card stream: the lines of before, with the card fields set or the card NULL */
    plan = (hub_api_plan_t){.streams = 4, .hub_encoded = 4, .bitrate_kbps = 128, .reason = HUB_API_PLAN_CPU};
    card = (hub_api_plan_card_t){.card_kbps = 96, .air_rate_mbps = 24};
    TEST_ASSERT_EQUAL_STRING("4 phone streams - 128 kbit/s (by stream count).",
                             hub_api_plan_text_card(&plan, &card, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("4 phone streams - 128 kbit/s (by stream count).", hub_api_plan_text_card(&plan, NULL, buf, sizeof buf));
    plan = (hub_api_plan_t){0};
    TEST_ASSERT_EQUAL_STRING("No phone streams.", hub_api_plan_text_card(&plan, &card, buf, sizeof buf));

    /* the encoder card's state (status.multicast.encoder.state) */
    TEST_ASSERT_EQUAL_STRING("absent", hub_api_encoder_state_name(HUB_API_ENCODER_ABSENT));
    TEST_ASSERT_EQUAL_STRING("identifying", hub_api_encoder_state_name(HUB_API_ENCODER_IDENTIFYING));
    TEST_ASSERT_EQUAL_STRING("up", hub_api_encoder_state_name(HUB_API_ENCODER_UP));
    TEST_ASSERT_EQUAL_STRING("lost", hub_api_encoder_state_name(HUB_API_ENCODER_LOST));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_encoder_state_name(4));
    TEST_ASSERT_EQUAL_INT(HUB_API_ENCODER_ABSENT, hub_api_encoder_state(false, false, false, 0));
    TEST_ASSERT_EQUAL_INT(HUB_API_ENCODER_IDENTIFYING, hub_api_encoder_state(true, false, false, 0));
    TEST_ASSERT_EQUAL_INT(HUB_API_ENCODER_IDENTIFYING, hub_api_encoder_state(true, true, false, 0)); /* up, no frames yet */
    TEST_ASSERT_EQUAL_INT(HUB_API_ENCODER_UP, hub_api_encoder_state(true, true, true, 0));
    TEST_ASSERT_EQUAL_INT(HUB_API_ENCODER_UP, hub_api_encoder_state(true, true, true, 2)); /* adopted again after a loss */
    TEST_ASSERT_EQUAL_INT(HUB_API_ENCODER_LOST, hub_api_encoder_state(true, false, false, 1));
    TEST_ASSERT_EQUAL_INT(HUB_API_ENCODER_LOST, hub_api_encoder_state(false, false, false, 1)); /* unregistered */
    TEST_ASSERT_EQUAL_INT(HUB_API_ENCODER_IDENTIFYING, hub_api_encoder_state(true, true, false, 1)); /* back, not adopted */

    /* planned: the enabled broadcasts and phone-only streams, while the phone streams are on */
    const show_profile_t m = mono8_two_phones();
    TEST_ASSERT_EQUAL_UINT(6, hub_api_plan_planned(&m, true));
    TEST_ASSERT_EQUAL_UINT(0, hub_api_plan_planned(&m, false));
}

/* Sixteen versions (2026-10-07): phone streams 5..12 like 1..4 in every comparison. */
static void test_phone_streams_twelve(void)
{
    show_profile_t a;
    show_profile_default_mono16(&a, "Cinema");
    char err[96];
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&a, err, sizeof err), err);
    TEST_ASSERT_FALSE(hub_api_phone_streams_in_use(&a));
    show_profile_t b = a;
    b.phone[11].enabled = true; /* [phone.12], stream 16, USB 16 */
    strcpy(b.phone[11].name, "Cinema PT-BR");
    strcpy(b.phone[11].lang, "por");
    TEST_ASSERT_TRUE_MESSAGE(show_profile_validate(&b, err, sizeof err), err);
    TEST_ASSERT_TRUE(hub_api_phone_streams_in_use(&b));
    unsigned rs = 99;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_PHONE, hub_api_profile_impact(&a, &b, 16, &rs));
    TEST_ASSERT_EQUAL_UINT(0, rs);
    TEST_ASSERT_EQUAL_UINT(1u << 11, hub_api_profile_phone_changes(&a, &b));
    char buf[256];
    TEST_ASSERT_EQUAL_STRING("Applying updates Cinema PT-BR on the phones: no Auracast broadcast restarts; phones "
                             "playing a stream that is switched off lose it.",
                             hub_api_phone_confirm_text(&b, 1u << 11, buf, sizeof buf));
    /* a route change of stream 12 while on: audio; its group: mcast */
    show_profile_t c = b;
    c.phone[11].usb_channel = 14;
    c.phone[10].usb_channel = 15;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_AUDIO, hub_api_profile_impact(&b, &c, 16, NULL));
    c = b;
    c.phone[11].group.ip[0] = 239;
    c.phone[11].group.ip[1] = 255;
    c.phone[11].group.ip[2] = 10;
    c.phone[11].group.ip[3] = 99;
    c.phone[11].group.port = 5098;
    TEST_ASSERT_EQUAL_UINT(HUB_API_IMPACT_MCAST, hub_api_profile_impact(&b, &c, 16, NULL));
    /* its name only: names; switching it on or off between films: the plan rule */
    c = b;
    strcpy(c.phone[11].name, "Cinema BR");
    TEST_ASSERT_TRUE(hub_api_profile_names_only(&b, &c, 16));
    TEST_ASSERT_FALSE(hub_api_profile_names_only(&a, &b, 16));
    TEST_ASSERT_TRUE(hub_api_profile_plan_only(&a, &b, 16));
    TEST_ASSERT_EQUAL_STRING("plan", hub_api_show_taken_rule(&a, &b, 16));
    /* its default group: 239.255.10.16:5034 */
    const show_mcast_group_t g = hub_api_phone_group(&a, 11);
    TEST_ASSERT_EQUAL_UINT(16, g.ip[3]);
    TEST_ASSERT_EQUAL_UINT(5034, g.port);
    TEST_ASSERT_EQUAL_UINT(0, hub_api_phone_group(&a, 12).port);
    /* planned: the four broadcasts and stream 12 */
    TEST_ASSERT_EQUAL_UINT(5, hub_api_plan_planned(&b, true));
    TEST_ASSERT_EQUAL_INT(16, HUB_API_STREAMS_ALL);
}

/* The live profile to the phone streams (p4-ctl/plan-live): a phone-only stream's air from net_mcast's state,
 * and K for net_mcast_set_laptop(). */
static void test_phone_air_and_k(void)
{
    /* not enabled: off, whatever net_mcast says */
    TEST_ASSERT_EQUAL_INT(HUB_API_PHONE_OFF, hub_api_phone_air(false, true, true, true, false));
    TEST_ASSERT_EQUAL_INT(HUB_API_PHONE_OFF, hub_api_phone_air(false, false, false, false, true));
    /* enabled and sent, the phone streams running on a link: on air */
    TEST_ASSERT_EQUAL_INT(HUB_API_PHONE_ON_AIR, hub_api_phone_air(true, true, true, true, false));
    /* enabled, but: not running, no link, not set up (paused, or not started yet), or its start failed */
    TEST_ASSERT_EQUAL_INT(HUB_API_PHONE_WAITING, hub_api_phone_air(true, false, true, true, false));
    TEST_ASSERT_EQUAL_INT(HUB_API_PHONE_WAITING, hub_api_phone_air(true, true, false, true, false));
    TEST_ASSERT_EQUAL_INT(HUB_API_PHONE_WAITING, hub_api_phone_air(true, true, true, false, false));
    TEST_ASSERT_EQUAL_INT(HUB_API_PHONE_WAITING, hub_api_phone_air(true, true, true, true, true));
    /* K: the build's until the profile has [multicast] hub_encode_max */
    const show_profile_t p = mono8_two_phones();
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_hub_encode_max(&p));
#ifdef SHOW_HUB_ENCODE_MAX /* contract/show-profile-plan: the profile's K */
    show_profile_t q = p;
    q.mcast_hub_encode_max = 8;
    TEST_ASSERT_EQUAL_UINT(8, hub_api_profile_hub_encode_max(&q));
#endif
}

/* The audio task's health (ADR-0028 point 2, 2026-10-08): the operator's line. */
static void test_stall_text(void)
{
    hub_api_stall_t s;
    memset(&s, 0, sizeof s);
    char buf[128];
    TEST_ASSERT_EQUAL_STRING("Audio: not measured yet.", hub_api_stall_text(&s, buf, sizeof buf));
    s.blocks_per_s = 200;
    s.load_pct = 38;
    s.worst = (hub_api_block_t){.block_us = 116060, .taps_us = 113600, .tap_us = 112900, .cause = "taps",
                                .tap = "stream", .at_ms = 4123456};
    TEST_ASSERT_EQUAL_STRING("Audio: on time, load 38 %; the slowest block took 116 ms (taps: stream).",
                             hub_api_stall_text(&s, buf, sizeof buf));
    s.worst = (hub_api_block_t){.block_us = 2340, .route_us = 1500, .cause = "router", .tap = "stream"};
    TEST_ASSERT_EQUAL_STRING("Audio: on time, load 38 %; the slowest block took 2.3 ms (router).",
                             hub_api_stall_text(&s, buf, sizeof buf));
    s.blocks_per_s = 147;
    s.now = (hub_api_block_t){.block_us = 30000, .cause = "taps", .tap = "wide"};
    TEST_ASSERT_EQUAL_STRING("Audio: BEHIND real time (147 blocks a second): every output breaks up; cause taps: wide.",
                             hub_api_stall_text(&s, buf, sizeof buf));
    s.now = (hub_api_block_t){0};
    s.worst.cause = "delay line";
    TEST_ASSERT_EQUAL_STRING("Audio: BEHIND real time (147 blocks a second): every output breaks up; cause delay line.",
                             hub_api_stall_text(&s, buf, sizeof buf));
    s.worst.cause = NULL; /* a hub without names: none */
    TEST_ASSERT_EQUAL_STRING("Audio: BEHIND real time (147 blocks a second): every output breaks up; cause none.",
                             hub_api_stall_text(&s, buf, sizeof buf));
    s.blocks_per_s = 199;
    s.worst = (hub_api_block_t){.block_us = 9950, .cause = "input"};
    TEST_ASSERT_EQUAL_STRING("Audio: on time, load 38 %; the slowest block took 10 ms (input).",
                             hub_api_stall_text(&s, buf, sizeof buf));
    TEST_ASSERT_FALSE(hub_api_stall_alarm(&s));

    /* 2026-11-05: followed by hub_ctl, 198 without the alarm is the note (a second seen on the kit at 15:53:24) */
    s.blocks_per_s = 198;
    s.now = (hub_api_block_t){.block_us = 7670, .route_us = 6100, .cause = "router", .tap = "none"};
    TEST_ASSERT_TRUE(hub_api_stall_alarm(&s)); /* not followed: the rule before */
    s.followed = true;
    TEST_ASSERT_FALSE(hub_api_stall_alarm(&s));
    TEST_ASSERT_EQUAL_STRING("Audio: slow for a moment (198 blocks a second); the output buffers covered it; cause "
                             "router.",
                             hub_api_stall_text(&s, buf, sizeof buf));
    TEST_ASSERT_TRUE(strlen(buf) < 128);
    s.alarm = true;
    TEST_ASSERT_TRUE(hub_api_stall_alarm(&s));
    TEST_ASSERT_EQUAL_STRING("Audio: BEHIND real time (198 blocks a second): every output breaks up; cause router.",
                             hub_api_stall_text(&s, buf, sizeof buf));
    s.blocks_per_s = 200; /* an alarm left over is no alarm on time */
    TEST_ASSERT_FALSE(hub_api_stall_alarm(&s));
    s.blocks_per_s = 0;
    TEST_ASSERT_FALSE(hub_api_stall_alarm(&s));
    TEST_ASSERT_EQUAL_STRING("Audio: not measured yet.", hub_api_stall_text(&s, buf, sizeof buf));
}

/* When the line is an alarm (control-api.md, 2026-11-05): growth of the counters, or 3 s under 199. */
static void test_stall_follow(void)
{
    hub_api_stall_follow_t f;
    memset(&f, 0, sizeof f);
    /* the first reading only takes the counters: a hub that was behind at boot is not behind now */
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 1000, 198, 41, 233, 7));
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 1500, 200, 41, 233, 7));
    /* the same second (eee3e6db, dmacushion): 198 once, behind_s, late and the underruns unchanged */
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 2000, 198, 41, 233, 7));
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 2500, 198, 41, 233, 7));
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 3000, 200, 41, 233, 7));
    /* under 199 for 3 s from the first reading under it: the alarm, until on time */
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 4000, 197, 41, 233, 7));
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 6500, 197, 41, 233, 7));
    TEST_ASSERT_TRUE(hub_api_stall_follow(&f, 7000, 197, 41, 233, 7));
    TEST_ASSERT_TRUE(hub_api_stall_follow(&f, 9000, 198, 41, 233, 7));
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 9500, 200, 41, 233, 7));
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 10000, 198, 41, 233, 7)); /* a new dip starts its own 3 s */
    /* each counter's growth: the alarm at once while slow, for 3 s */
    TEST_ASSERT_TRUE(hub_api_stall_follow(&f, 10500, 196, 42, 233, 7)); /* behind_s */
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 11000, 200, 42, 233, 7)); /* on time: no alarm */
    TEST_ASSERT_TRUE(hub_api_stall_follow(&f, 11500, 198, 42, 233, 7)); /* slow again within 3 s of the growth */
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 13500, 200, 42, 233, 7));
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 14000, 198, 42, 233, 7)); /* 3.5 s after it: a note again */
    TEST_ASSERT_TRUE(hub_api_stall_follow(&f, 14500, 198, 42, 234, 7)); /* late_blocks */
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 17500, 200, 42, 234, 7));
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 18000, 198, 42, 234, 7));
    TEST_ASSERT_TRUE(hub_api_stall_follow(&f, 18500, 198, 42, 234, 8)); /* an underrun */
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 18600, 0, 42, 234, 9)); /* nothing measured: never the alarm */
    /* a growth while on time is no alarm, but counts if the task slows within 3 s */
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 30000, 200, 43, 234, 9));
    TEST_ASSERT_TRUE(hub_api_stall_follow(&f, 32900, 198, 43, 234, 9));
    TEST_ASSERT_FALSE(hub_api_stall_follow(&f, 33000, 198, 43, 234, 9));
}

/* The kit's load (ADR-0028 point 7, 2026-10-08): the sound names and the line. */
static void test_load_text(void)
{
    static const char *const want[] = {"off", "active", "shared", "asleep", "not_sent"};
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_EQUAL_STRING(want[i], hub_api_sound_name(i));
    }
    TEST_ASSERT_EQUAL_STRING("?", hub_api_sound_name(5));
    hub_api_load_t l = {.cycle_pct = 35, .margin_pct = 70, .streams_with_sound = 2, .shared = 1, .asleep = 1};
    char buf[96];
    TEST_ASSERT_EQUAL_STRING("Kit load 35 %: 2 streams with sound, 1 shared, 1 asleep; 0 lost.",
                             hub_api_load_text(&l, buf, sizeof buf));
    l = (hub_api_load_t){.cycle_pct = 82, .streams_with_sound = 1, .not_sent = 1, .lost = 1250};
    TEST_ASSERT_EQUAL_STRING("Kit load 82 %: 1 stream with sound, 0 shared, 0 asleep; 1 not sent; 1250 lost.",
                             hub_api_load_text(&l, buf, sizeof buf));
    l = (hub_api_load_t){.cycle_pct = 255, .streams_with_sound = 16, .shared = 16, .asleep = 16, .not_sent = 16,
                         .lost = 4294967295u};
    TEST_ASSERT_TRUE(strlen(hub_api_load_text(&l, buf, sizeof buf)) < sizeof buf - 1);
}

/* show_profile's card message: "this Inclusia has" since our naming of 2026-10-04 (U15,
 * profile/inclusia-naming), "this hub has" before; either passes, so this test holds on main before
 * and after profile's branch merges. */
static void assert_card_message(unsigned file_channels, unsigned card_channels, const char *err)
{
    char hub[96], inclusia[96];
    snprintf(hub, sizeof hub, "profile for the %u-channel USB card; this hub has the %u-channel card", file_channels,
             card_channels);
    snprintf(inclusia, sizeof inclusia, "profile for the %u-channel USB card; this Inclusia has the %u-channel card",
             file_channels, card_channels);
    TEST_ASSERT_TRUE_MESSAGE(strcmp(err, hub) == 0 || strcmp(err, inclusia) == 0, err);
}

static void test_card_check(void)
{
    show_profile_t p = cinema(); /* input_channels = 4, as a file without the key */
    char err[96] = "unchanged";
    TEST_ASSERT_TRUE(hub_api_card_check(&p, 4, err, sizeof err));
    TEST_ASSERT_EQUAL_STRING("unchanged", err);
    TEST_ASSERT_FALSE(hub_api_card_check(&p, 8, err, sizeof err));
    assert_card_message(4, 8, err);
    p.input_channels = 8;
    TEST_ASSERT_FALSE(hub_api_card_check(&p, 4, err, sizeof err));
    assert_card_message(8, 4, err);

    /* One file for both cards (hub_ctl's reload and apply use show_profile_for_card()): an 8-channel
     * profile with the 4-channel default routes plays on the 4-channel card as the 4-channel
     * default does, so taking it there changes nothing that is heard. */
    const show_profile_t four = cinema();
    show_profile_default_ch(&p, "Cinema", 8);
    TEST_ASSERT_TRUE(show_profile_set_other_card(&p, 4));
    TEST_ASSERT_TRUE(show_profile_for_card(&p, 4, err, sizeof err));
    TEST_ASSERT_EQUAL_UINT8(4, p.input_channels);
    TEST_ASSERT_EQUAL_UINT8(8, p.other.input_channels);
    TEST_ASSERT_TRUE(hub_api_card_check(&p, 4, err, sizeof err));
    TEST_ASSERT_TRUE(show_profile_validate(&p, err, sizeof err));
    unsigned rs = 1;
    TEST_ASSERT_EQUAL_UINT(0, hub_api_profile_impact(&four, &p, 4, &rs));
    TEST_ASSERT_EQUAL_UINT(0, rs);
    /* Without a section for this card: refused with the card check's message. */
    show_profile_default_ch(&p, "Cinema", 8);
    TEST_ASSERT_FALSE(show_profile_for_card(&p, 4, err, sizeof err));
    assert_card_message(8, 4, err);
}

/* ------------------------------------------------------------------------- */
/* Findings                                                                   */
/* ------------------------------------------------------------------------- */

static hub_api_finding_t F(unsigned kind, int ch, int ch2, int other, int sug, int sug2)
{
    return (hub_api_finding_t){(uint8_t)kind, (int8_t)ch, (int8_t)ch2, (int8_t)other, (int8_t)sug, (int8_t)sug2, false};
}

static void test_kind_names(void)
{
    TEST_ASSERT_EQUAL_STRING("", hub_api_finding_kind_name(HUB_API_FINDING_NONE));
    TEST_ASSERT_EQUAL_STRING("SILENT", hub_api_finding_kind_name(HUB_API_FINDING_SILENT));
    TEST_ASSERT_EQUAL_STRING("PAIR_SPLIT", hub_api_finding_kind_name(HUB_API_FINDING_PAIR_SPLIT));
    TEST_ASSERT_EQUAL_STRING("MIX_NOT_PAIR", hub_api_finding_kind_name(HUB_API_FINDING_MIX_NOT_PAIR));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_finding_kind_name(8));
}

static void test_finding_texts(void)
{
    const show_profile_t p = cinema();
    char buf[200];
    hub_api_finding_t f = F(HUB_API_FINDING_PAIR_SPLIT, 0, -1, 1, 0, 1);
    TEST_ASSERT_EQUAL_STRING("Cinema INT and Cinema EL play the two halves of one stereo pair. Suggested: USB 1+2 (mono mix).",
                             hub_api_finding_text(&f, 0, &p, buf, sizeof buf));
    f = F(HUB_API_FINDING_PAIR_SPLIT, 1, -1, 0, -1, -1);
    TEST_ASSERT_EQUAL_STRING("Cinema EL and Cinema INT play the two halves of one stereo pair. Choose a source.",
                             hub_api_finding_text(&f, 1, &p, buf, sizeof buf));
    f = F(HUB_API_FINDING_SILENT, 3, -1, -1, -1, -1);
    TEST_ASSERT_EQUAL_STRING("Cinema KIDS plays USB 4, which is silent while other channels play. Choose a source.",
                             hub_api_finding_text(&f, 3, &p, buf, sizeof buf));
    f = F(HUB_API_FINDING_SILENT, 4, 5, -1, -1, -1);
    TEST_ASSERT_EQUAL_STRING("Cinema AD plays USB 5+6, which are silent while other channels play. Choose a source.",
                             hub_api_finding_text(&f, 2, &p, buf, sizeof buf));
    f = F(HUB_API_FINDING_PAIR_UNMIXED, 0, -1, -1, 0, 1);
    TEST_ASSERT_EQUAL_STRING("Cinema INT plays USB 1, one half of the stereo pair USB 1+2. Suggested: USB 1+2 (mono mix).",
                             hub_api_finding_text(&f, 0, &p, buf, sizeof buf));
    f = F(HUB_API_FINDING_DUPLICATE, 2, -1, 0, 3, -1);
    TEST_ASSERT_EQUAL_STRING("Cinema AD carries the same audio as Cinema INT (USB 3). Suggested: USB 4.",
                             hub_api_finding_text(&f, 2, &p, buf, sizeof buf));
    f = F(HUB_API_FINDING_MIX_HALF_SILENT, 2, 3, -1, 2, -1);
    TEST_ASSERT_EQUAL_STRING("Cinema EL mixes USB 3+4, but USB 4 is silent: 6 dB too quiet. Suggested: USB 3.",
                             hub_api_finding_text(&f, 1, &p, buf, sizeof buf));
    f = F(HUB_API_FINDING_MIX_ANTIPHASE, 5, 4, -1, 4, -1);
    TEST_ASSERT_EQUAL_STRING("Cinema AD mixes USB 5+6 in anti-phase: the mix cancels. Suggested: USB 5.",
                             hub_api_finding_text(&f, 2, &p, buf, sizeof buf));
    f = F(HUB_API_FINDING_MIX_NOT_PAIR, 0, 1, -1, -1, -1);
    TEST_ASSERT_EQUAL_STRING("Cinema INT mixes USB 1+2, which do not sound like one stereo pair (two versions?). Choose a source.",
                             hub_api_finding_text(&f, 0, &p, buf, sizeof buf));
    f = F(HUB_API_FINDING_NONE, 0, -1, -1, -1, -1);
    TEST_ASSERT_EQUAL_STRING("", hub_api_finding_text(&f, 0, &p, buf, sizeof buf));
}

static void test_dismissals(void)
{
    hub_api_dismissals_t d;
    memset(&d, 0, sizeof d);
    hub_api_route_t routes[SHOW_MAX_BROADCASTS] = {R(0, -1), R(1, -1), R(2, -1), R(3, -1)};
    hub_api_finding_t f[SHOW_MAX_BROADCASTS];
    memset(f, 0, sizeof f);
    f[0] = F(HUB_API_FINDING_PAIR_SPLIT, 0, -1, 1, 0, 1);
    f[1] = F(HUB_API_FINDING_PAIR_SPLIT, 1, -1, 0, -1, -1);

    hub_api_apply_dismissals(&d, f, routes);
    TEST_ASSERT_FALSE(f[0].dismissed);
    hub_api_dismiss(&d, 1, &f[1], routes[1]);
    hub_api_apply_dismissals(&d, f, routes);
    TEST_ASSERT_TRUE(f[1].dismissed);
    TEST_ASSERT_FALSE(f[0].dismissed);
    /* It holds while nothing changes. */
    hub_api_apply_dismissals(&d, f, routes);
    TEST_ASSERT_TRUE(f[1].dismissed);

    /* The routing changes: the dismissal ends, also when the same finding comes back. */
    routes[1] = R(3, -1);
    hub_api_apply_dismissals(&d, f, routes);
    TEST_ASSERT_FALSE(f[1].dismissed);
    routes[1] = R(1, -1);
    hub_api_apply_dismissals(&d, f, routes);
    TEST_ASSERT_FALSE(f[1].dismissed);

    /* The finding changes (another suggestion): shown again. */
    hub_api_dismiss(&d, 1, &f[1], routes[1]);
    f[1].sug_ch = 1;
    f[1].sug_ch2 = 2;
    hub_api_apply_dismissals(&d, f, routes);
    TEST_ASSERT_FALSE(f[1].dismissed);

    /* The finding goes away and comes back: shown again. */
    f[1] = F(HUB_API_FINDING_PAIR_SPLIT, 1, -1, 0, -1, -1);
    hub_api_dismiss(&d, 1, &f[1], routes[1]);
    hub_api_finding_t saved = f[1];
    f[1].kind = HUB_API_FINDING_NONE;
    hub_api_apply_dismissals(&d, f, routes);
    f[1] = saved;
    hub_api_apply_dismissals(&d, f, routes);
    TEST_ASSERT_FALSE(f[1].dismissed);

    /* Nothing to dismiss, or no such broadcast: ignored. */
    hub_api_finding_t none = F(HUB_API_FINDING_NONE, 0, -1, -1, -1, -1);
    hub_api_dismiss(&d, 2, &none, routes[2]);
    hub_api_dismiss(&d, 7, &f[0], routes[0]);
    TEST_ASSERT_FALSE(d.on[2]);
}

static router_check_finding_t RF(router_check_kind_t kind, int bus, int side, int ch, int ch2, int obus, int oside,
                                 int sug, int sug2)
{
    return (router_check_finding_t){kind, (uint8_t)bus, (uint8_t)side, (int8_t)ch, (int8_t)ch2, (int8_t)obus,
                                    (int8_t)oside, (int8_t)sug, (int8_t)sug2};
}

static void test_findings_from_check(void)
{
    show_profile_t p = cinema();
    /* EL and KIDS swap places: EL on board B slot 1, KIDS on board A slot 1. */
    p.bcast[1].board = 'B';
    p.bcast[3].board = 'A';
    hub_api_finding_t out[SHOW_MAX_BROADCASTS];
    const router_check_finding_t rf[] = {
        RF(ROUTER_CHECK_PAIR_SPLIT, 0, 0, 0, -1, 0, 1, 0, 1),     /* A0 = INT, other A1 = KIDS */
        RF(ROUTER_CHECK_SILENT, 1, 1, 1, -1, -1, -1, -1, -1),     /* B1 = EL */
        RF(ROUTER_CHECK_MIX_NOT_PAIR, 1, 0, 2, 3, -1, -1, -1, -1), /* B0 = AD */
    };
    hub_api_findings_from_check(&p, rf, 3, out);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_FINDING_PAIR_SPLIT, out[0].kind);
    TEST_ASSERT_EQUAL_INT8(3, out[0].other);
    TEST_ASSERT_EQUAL_INT8(0, out[0].sug_ch);
    TEST_ASSERT_EQUAL_INT8(1, out[0].sug_ch2);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_FINDING_SILENT, out[1].kind);
    TEST_ASSERT_EQUAL_INT8(-1, out[1].other);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_FINDING_MIX_NOT_PAIR, out[2].kind);
    TEST_ASSERT_EQUAL_INT8(2, out[2].ch);
    TEST_ASSERT_EQUAL_INT8(3, out[2].ch2);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_FINDING_NONE, out[3].kind);
    TEST_ASSERT_FALSE(out[0].dismissed);
    /* A finding on an output without a broadcast is dropped. */
    p.bcast[1].enabled = false;
    hub_api_findings_from_check(&p, rf, 3, out);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_FINDING_NONE, out[1].kind);
    hub_api_findings_from_check(&p, rf, 0, out);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        TEST_ASSERT_EQUAL_UINT8(HUB_API_FINDING_NONE, out[i].kind);
    }
}

/*
 * The control task's path end to end: router_check fed with windows of two stereo pairs (USB 1+2,
 * 3+4) while the default profile plays them as four mono versions, run against the map that plays,
 * turned into findings per broadcast, and the texts.
 */
static void test_check_end_to_end(void)
{
    static router_check_t ck;
    TEST_ASSERT_TRUE(router_check_init(&ck, NULL, 4));
    for (uint32_t w = 1; w <= 40; w++) {
        router_check_window_t win;
        memset(&win, 0, sizeof win);
        win.seq = w;
        win.frames = 3000;
        win.in_channels = 4;
        for (int c = 0; c < 4; c++) {
            win.sumsq[c] = 0.01f * 3000.0f; /* -20 dBFS each */
            win.hash[c] = 1000u + (uint32_t)c + 7u * w;
        }
        win.cross[0] = 0.8f * win.sumsq[0]; /* 1+2 correlated: a pair */
        win.cross[1] = 0.0f;                /* 2 and 3 unrelated */
        win.cross[2] = 0.8f * win.sumsq[2]; /* 3+4: a pair */
        router_check_feed(&ck, &win);
    }
    show_profile_t p = cinema();
    hub_api_route_t routes[SHOW_MAX_BROADCASTS];
    hub_api_profile_routes(&p, 4, routes);
    router_map_t map;
    hub_api_build_map(&p, 4, routes, &map);
    router_check_finding_t rf[ROUTER_CHECK_MAX_FINDINGS];
    size_t n = router_check_run(&ck, &map, rf, ROUTER_CHECK_MAX_FINDINGS);
    hub_api_finding_t f[SHOW_MAX_BROADCASTS];
    hub_api_findings_from_check(&p, rf, n, f);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_FINDING_PAIR_SPLIT, f[0].kind);
    TEST_ASSERT_EQUAL_INT8(1, f[0].other);
    TEST_ASSERT_EQUAL_INT8(0, f[0].sug_ch);
    TEST_ASSERT_EQUAL_INT8(1, f[0].sug_ch2);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_FINDING_PAIR_SPLIT, f[1].kind);
    TEST_ASSERT_EQUAL_INT8(-1, f[1].sug_ch); /* the right half chooses */
    TEST_ASSERT_EQUAL_UINT8(HUB_API_FINDING_PAIR_SPLIT, f[2].kind);
    TEST_ASSERT_EQUAL_INT8(2, f[2].sug_ch);
    TEST_ASSERT_EQUAL_INT8(3, f[2].sug_ch2);
    char buf[200];
    TEST_ASSERT_EQUAL_STRING("Cinema INT and Cinema EL play the two halves of one stereo pair. Suggested: USB 1+2 (mono mix).",
                             hub_api_finding_text(&f[0], 0, &p, buf, sizeof buf));

    /* The operator applies INT's suggestion: INT mixes 1+2, and the pair finding goes. */
    routes[0] = R(0, 1);
    hub_api_build_map(&p, 4, routes, &map);
    n = router_check_run(&ck, &map, rf, ROUTER_CHECK_MAX_FINDINGS);
    hub_api_findings_from_check(&p, rf, n, f);
    TEST_ASSERT_EQUAL_UINT8(HUB_API_FINDING_NONE, f[0].kind);

    /* The routing test plays overrides: no findings for those outputs. */
    for (int b = 0; b < ROUTER_BUSES; b++) {
        for (int s = 0; s < ROUTER_SIDES; s++) {
            map.ovr[b][s].buf = (const int16_t *)buf;
            map.ovr[b][s].len = 1;
        }
    }
    TEST_ASSERT_EQUAL_UINT(0, router_check_run(&ck, &map, rf, ROUTER_CHECK_MAX_FINDINGS));
}

/* ------------------------------------------------------------------------- */
/* Requests, who asks, the journal                                            */
/* ------------------------------------------------------------------------- */

static void test_cmd_names(void)
{
    for (unsigned c = 0; c < HUB_API_CMDS; c++) {
        hub_api_cmd_t back;
        TEST_ASSERT_TRUE(hub_api_cmd_parse(hub_api_cmd_name((hub_api_cmd_t)c), &back));
        TEST_ASSERT_EQUAL((int)c, (int)back);
    }
    TEST_ASSERT_EQUAL_STRING("suggestion_dismiss", hub_api_cmd_name(HUB_API_CMD_SUGGESTION_DISMISS));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_cmd_name((hub_api_cmd_t)HUB_API_CMDS));
    hub_api_cmd_t c;
    TEST_ASSERT_FALSE(hub_api_cmd_parse("Start", &c));
    TEST_ASSERT_FALSE(hub_api_cmd_parse("", &c));
    TEST_ASSERT_FALSE(hub_api_cmd_parse(NULL, &c));
}

static void test_err_texts(void)
{
    /* api_sim's words for the same errors. */
    TEST_ASSERT_EQUAL_STRING("", hub_api_err_text(HUB_API_OK));
    TEST_ASSERT_EQUAL_STRING("Show mode is on: leave show mode first.", hub_api_err_text(HUB_API_ERR_SHOW_MODE));
    TEST_ASSERT_EQUAL_STRING("On air: confirm first.", hub_api_err_text(HUB_API_ERR_CONFIRM_REQUIRED));
    TEST_ASSERT_EQUAL_STRING("Wrong PIN.", hub_api_err_text(HUB_API_ERR_PIN_WRONG));
    TEST_ASSERT_EQUAL_STRING("This change needs the hub PIN.", hub_api_err_text(HUB_API_ERR_PIN_REQUIRED));
    TEST_ASSERT_EQUAL_STRING("Too many wrong PINs: wait and try again.", hub_api_err_text(HUB_API_ERR_LOCKED_OUT));
    for (int e = 1; e <= (int)HUB_API_ERR_NO_CARD; e++) {
        TEST_ASSERT_TRUE(strlen(hub_api_err_text((hub_api_err_t)e)) > 5);
    }
}

static void test_journal_text(void)
{
    const hub_api_who_t touch = {HUB_API_FROM_TOUCH, NULL, NULL};
    const hub_api_who_t cable = {HUB_API_FROM_CABLE, "hubctl", NULL};
    const hub_api_who_t lan = {HUB_API_FROM_LAN, "op-app/0.2", "192.168.50.20"};
    char buf[160];

    hub_api_req_t rq = {.cmd = HUB_API_CMD_ROUTE, .broadcast = 1, .ch = 2, .ch2 = 3, .confirmed = true};
    TEST_ASSERT_EQUAL_STRING("cable hubctl route broadcast=2 ch=2 ch2=3 confirm=1 -> OK",
                             hub_api_journal_text(&cable, &rq, "OK", buf, sizeof buf));
    rq.confirmed = false;
    TEST_ASSERT_EQUAL_STRING("touch route broadcast=2 ch=2 ch2=3 -> CONFIRM_REQUIRED",
                             hub_api_journal_text(&touch, &rq, "CONFIRM_REQUIRED", buf, sizeof buf));

    rq = (hub_api_req_t){.cmd = HUB_API_CMD_PROFILE_SAVE, .name = "a.ini", .text = "[show]\n", .text_len = 812};
    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 op-app/0.2 profile_save name=a.ini bytes=812 -> OK",
                             hub_api_journal_text(&lan, &rq, "OK", buf, sizeof buf));

    /* START takes no confirm, even when a front end sends one; STOP and show_mode do. */
    rq = (hub_api_req_t){.cmd = HUB_API_CMD_START, .confirmed = true};
    TEST_ASSERT_EQUAL_STRING("touch start -> OK", hub_api_journal_text(&touch, &rq, "OK", buf, sizeof buf));
    rq.cmd = HUB_API_CMD_STOP;
    TEST_ASSERT_EQUAL_STRING("touch stop confirm=1 -> OK", hub_api_journal_text(&touch, &rq, "OK", buf, sizeof buf));
    rq = (hub_api_req_t){.cmd = HUB_API_CMD_SHOW_MODE, .on = false};
    TEST_ASSERT_EQUAL_STRING("cable hubctl show_mode on=0 -> PENDING",
                             hub_api_journal_text(&cable, &rq, "PENDING", buf, sizeof buf));

    rq = (hub_api_req_t){.cmd = HUB_API_CMD_ROUTE_RESET, .broadcast = -1, .confirmed = true};
    TEST_ASSERT_EQUAL_STRING("touch route_reset broadcast=all confirm=1 -> OK",
                             hub_api_journal_text(&touch, &rq, "OK", buf, sizeof buf));
    rq = (hub_api_req_t){.cmd = HUB_API_CMD_MONITOR, .by_broadcast = true, .broadcast = -1};
    TEST_ASSERT_EQUAL_STRING("touch monitor broadcast=-1 -> OK", hub_api_journal_text(&touch, &rq, "OK", buf, sizeof buf));
    rq = (hub_api_req_t){.cmd = HUB_API_CMD_MONITOR, .ch = 3, .confirmed = true};
    TEST_ASSERT_EQUAL_STRING("touch monitor channel=3 -> SHOW_MODE",
                             hub_api_journal_text(&touch, &rq, "SHOW_MODE", buf, sizeof buf));
    rq = (hub_api_req_t){.cmd = HUB_API_CMD_SUGGESTION_DISMISS, .broadcast = 3, .confirmed = true};
    TEST_ASSERT_EQUAL_STRING("touch suggestion_dismiss broadcast=4 -> OK",
                             hub_api_journal_text(&touch, &rq, "OK", buf, sizeof buf));

    /* Words from outside stay one word each, and short. */
    const hub_api_who_t odd = {HUB_API_FROM_LAN, "my app\t1.0", ""};
    rq = (hub_api_req_t){.cmd = HUB_API_CMD_PROFILE_DELETE,
                         .name = "a name with spaces\nand a line break that goes on for far too long.ini"};
    TEST_ASSERT_EQUAL_STRING("lan my_app_1.0 profile_delete name=a_name_with_spaces_and_a_line_break_that -> NOT_FOUND",
                             hub_api_journal_text(&odd, &rq, "NOT_FOUND", buf, sizeof buf));
    rq.name = NULL;
    TEST_ASSERT_EQUAL_STRING("touch profile_delete name= -> BAD_ARG", hub_api_journal_text(&touch, &rq, "BAD_ARG", buf, sizeof buf));

    TEST_ASSERT_EQUAL_STRING("lan 192.168.50.20 op-app/0.2", hub_api_who_text(&lan, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("cable hubctl", hub_api_who_text(&cable, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("touch", hub_api_who_text(&touch, buf, sizeof buf));

    /* The longest entry fits 160 bytes. */
    char name[64];
    memset(name, 'x', sizeof name - 1);
    name[sizeof name - 1] = '\0';
    char client[64];
    memcpy(client, name, sizeof client);
    const hub_api_who_t big = {HUB_API_FROM_LAN, client, "255.255.255.255"};
    rq = (hub_api_req_t){.cmd = HUB_API_CMD_PROFILE_SAVE, .name = name, .text_len = 8192};
    hub_api_journal_text(&big, &rq, "CONFIRM_REQUIRED", buf, sizeof buf);
    TEST_ASSERT_TRUE(strlen(buf) < 159);
    TEST_ASSERT_EQUAL_STRING(" -> CONFIRM_REQUIRED", buf + strlen(buf) - strlen(" -> CONFIRM_REQUIRED"));
}

static void test_reset_confirm_text(void)
{
    const show_profile_t p = cinema();
    char buf[160];
    TEST_ASSERT_EQUAL_STRING("Cinema INT and Cinema EL: back to the profile's routes.",
                             hub_api_reset_confirm_text(&p, 0x3u, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("Cinema EL: back to the profile's routes.", hub_api_reset_confirm_text(&p, 0x2u, buf, sizeof buf));
    TEST_ASSERT_EQUAL_STRING("-: back to the profile's routes.", hub_api_reset_confirm_text(&p, 0, buf, sizeof buf));
}

/* ------------------------------------------------------------------------- */
/* The PIN                                                                    */
/* ------------------------------------------------------------------------- */

static void test_pin_valid_and_equal(void)
{
    TEST_ASSERT_TRUE(hub_api_pin_valid("246810"));
    TEST_ASSERT_TRUE(hub_api_pin_valid("123456789012"));
    TEST_ASSERT_FALSE(hub_api_pin_valid("12345"));
    TEST_ASSERT_FALSE(hub_api_pin_valid("1234567890123"));
    TEST_ASSERT_FALSE(hub_api_pin_valid("12345a"));
    TEST_ASSERT_FALSE(hub_api_pin_valid(" 123456"));
    TEST_ASSERT_FALSE(hub_api_pin_valid(""));
    TEST_ASSERT_FALSE(hub_api_pin_valid(NULL));

    TEST_ASSERT_TRUE(hub_api_pin_equal("246810", "246810"));
    TEST_ASSERT_FALSE(hub_api_pin_equal("246810", "246811"));
    TEST_ASSERT_FALSE(hub_api_pin_equal("246810", "2468100"));
    TEST_ASSERT_FALSE(hub_api_pin_equal("246810", "24681"));
    TEST_ASSERT_FALSE(hub_api_pin_equal("246810", ""));
    TEST_ASSERT_FALSE(hub_api_pin_equal("246810", NULL));
    TEST_ASSERT_TRUE(hub_api_pin_equal(NULL, ""));
    /* A given PIN longer than what is compared is never equal, even with the same start. */
    TEST_ASSERT_FALSE(hub_api_pin_equal("246810", "246810246810246810246810246810246810"));
}

static void test_pin_lockout(void)
{
    hub_api_pin_guard_t g = {0};
    hub_api_pin_result_t r;
    uint64_t now = 1000;

    TEST_ASSERT_EQUAL(HUB_API_ERR_PIN_NOT_SET, hub_api_pin_check(&g, "", "246810", now, &r));
    TEST_ASSERT_EQUAL(HUB_API_ERR_PIN_NOT_SET, hub_api_pin_check(&g, NULL, "246810", now, &r));
    TEST_ASSERT_EQUAL(HUB_API_ERR_PIN_REQUIRED, hub_api_pin_check(&g, "246810", "", now, &r));
    TEST_ASSERT_FALSE(r.counted);
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_pin_check(&g, "246810", "246810", now, NULL));

    /* Four wrong PINs: PIN_WRONG with the attempts left. */
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL(HUB_API_ERR_PIN_WRONG, hub_api_pin_check(&g, "246810", "111111", now, &r));
        TEST_ASSERT_TRUE(r.counted);
        TEST_ASSERT_EQUAL_INT(4 - i, r.attempts_left);
    }
    /* The fifth locks for 60 s; meanwhile the right PIN is refused too; a missing one as well. */
    TEST_ASSERT_EQUAL(HUB_API_ERR_LOCKED_OUT, hub_api_pin_check(&g, "246810", "111111", now, &r));
    TEST_ASSERT_TRUE(r.locked_now);
    TEST_ASSERT_EQUAL_UINT32(60000, r.retry_after_ms);
    now += 10000;
    TEST_ASSERT_EQUAL(HUB_API_ERR_LOCKED_OUT, hub_api_pin_check(&g, "246810", "246810", now, &r));
    TEST_ASSERT_FALSE(r.locked_now);
    TEST_ASSERT_EQUAL_UINT32(50000, r.retry_after_ms);
    TEST_ASSERT_EQUAL(HUB_API_ERR_LOCKED_OUT, hub_api_pin_check(&g, "246810", "", now, &r));

    /* After the lockout each further wrong PIN locks again, twice as long, up to 15 min. */
    const uint32_t expect[] = {120000, 240000, 480000, 900000, 900000};
    for (unsigned i = 0; i < sizeof expect / sizeof expect[0]; i++) {
        now = g.locked_until;
        TEST_ASSERT_EQUAL(HUB_API_ERR_LOCKED_OUT, hub_api_pin_check(&g, "246810", "999999", now, &r));
        TEST_ASSERT_TRUE(r.locked_now);
        TEST_ASSERT_EQUAL_UINT32(expect[i], r.retry_after_ms);
    }

    /* A right PIN after the lockout resets the count and the length. */
    now = g.locked_until;
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_pin_check(&g, "246810", "246810", now, &r));
    TEST_ASSERT_EQUAL(HUB_API_ERR_PIN_WRONG, hub_api_pin_check(&g, "246810", "111111", now, &r));
    TEST_ASSERT_EQUAL_INT(4, r.attempts_left);
    for (int i = 0; i < 3; i++) {
        hub_api_pin_check(&g, "246810", "111111", now, &r);
    }
    TEST_ASSERT_EQUAL(HUB_API_ERR_LOCKED_OUT, hub_api_pin_check(&g, "246810", "111111", now, &r));
    TEST_ASSERT_EQUAL_UINT32(60000, r.retry_after_ms);
}

static void test_lan_pin_check(void)
{
    /* ADR-0013 on: OK for any PIN (none, wrong, right, and with no hub PIN), nothing counted, the
     * lockout neither started nor consulted, *r zeroed. */
    hub_api_pin_guard_t g = {0};
    hub_api_pin_result_t r;
    const uint64_t now = 5000;
    const char *given[] = {NULL, "", "111111", "246810", "not digits"};
    for (int i = 0; i < 10; i++) {
        memset(&r, 0xA5, sizeof r);
        TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_lan_pin_check(true, &g, "246810", given[i % 5], now, &r));
        TEST_ASSERT_FALSE(r.counted);
        TEST_ASSERT_FALSE(r.locked_now);
        TEST_ASSERT_EQUAL_INT(0, r.attempts_left);
        TEST_ASSERT_EQUAL_UINT32(0, r.retry_after_ms);
    }
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_lan_pin_check(true, &g, "", NULL, now, NULL));
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_lan_pin_check(true, &g, NULL, "111111", now, &r));
    TEST_ASSERT_EQUAL_UINT32(0, g.fails);
    TEST_ASSERT_EQUAL_UINT32(0, g.lock_ms);
    TEST_ASSERT_EQUAL_UINT64(0, g.locked_until);

    /* A guard locked while the PIN path was on: the open check ignores it and leaves it as it was. */
    hub_api_pin_guard_t locked = {HUB_API_PIN_TRIES, HUB_API_PIN_LOCK_MS, now + HUB_API_PIN_LOCK_MS};
    hub_api_pin_guard_t before = locked;
    TEST_ASSERT_EQUAL(HUB_API_OK, hub_api_lan_pin_check(true, &locked, "246810", "111111", now, &r));
    TEST_ASSERT_EQUAL_MEMORY(&before, &locked, sizeof locked);

    /* Off: exactly hub_api_pin_check(). */
    hub_api_pin_guard_t a = {0}, b = {0};
    hub_api_pin_result_t ra, rb;
    const char *seq[] = {"", "111111", "111111", "246810", "111111", "111111", "111111", "111111", "111111", "246810"};
    for (int i = 0; i < 10; i++) {
        const hub_api_err_t ea = hub_api_lan_pin_check(false, &a, "246810", seq[i], now, &ra);
        const hub_api_err_t eb = hub_api_pin_check(&b, "246810", seq[i], now, &rb);
        TEST_ASSERT_EQUAL(eb, ea);
        TEST_ASSERT_EQUAL_MEMORY(&rb, &ra, sizeof ra);
        TEST_ASSERT_EQUAL_MEMORY(&b, &a, sizeof a);
    }
    TEST_ASSERT_EQUAL(HUB_API_ERR_LOCKED_OUT, hub_api_lan_pin_check(false, &a, "246810", "246810", now, NULL));
    TEST_ASSERT_EQUAL(HUB_API_ERR_PIN_NOT_SET, hub_api_lan_pin_check(false, &g, "", "246810", now, &r));
    /* Asked with no PIN (info.needs_pin): no side effect, open or not. */
    hub_api_pin_guard_t c = {0};
    TEST_ASSERT_EQUAL(HUB_API_ERR_PIN_REQUIRED, hub_api_lan_pin_check(false, &c, "246810", NULL, now, &r));
    TEST_ASSERT_FALSE(r.counted);
    TEST_ASSERT_EQUAL_UINT32(0, c.fails);
}

/* ------------------------------------------------------------------------- */
/* The venue details                                                          */
/* ------------------------------------------------------------------------- */

static void test_venue_names(void)
{
    /* info.venue's keys in hub_storage_venue_field_t order (wifi_name, name, url) and the source names
     * in hub_storage_venue_src_t order (DEFAULT, SET, INVALID), as api_sim writes them. */
    TEST_ASSERT_EQUAL_INT(3, HUB_API_VENUE_FIELDS);
    TEST_ASSERT_EQUAL_STRING("wifi_name", hub_api_venue_key(0));
    TEST_ASSERT_EQUAL_STRING("name", hub_api_venue_key(1));
    TEST_ASSERT_EQUAL_STRING("url", hub_api_venue_key(2));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_venue_key(3));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_venue_key(-1));
    TEST_ASSERT_EQUAL_STRING("default", hub_api_venue_source_name(0));
    TEST_ASSERT_EQUAL_STRING("control.ini", hub_api_venue_source_name(1));
    TEST_ASSERT_EQUAL_STRING("invalid", hub_api_venue_source_name(2));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_venue_source_name(3));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_venue_source_name(-1));
}

/* ------------------------------------------------------------------------- */
/* Phones listening: direct copies to each phone                              */
/* ------------------------------------------------------------------------- */

static void test_direct_setting(void)
{
    enum { DEF = 0, SET = 1, BAD = 2 };
    /* info.direct's keys in hub_storage_direct_key_t order (on, max_copies, frames), as api_sim writes them. */
    TEST_ASSERT_EQUAL_INT(3, HUB_API_DIRECT_KEYS);
    TEST_ASSERT_EQUAL_STRING("on", hub_api_direct_key(0));
    TEST_ASSERT_EQUAL_STRING("max_copies", hub_api_direct_key(1));
    TEST_ASSERT_EQUAL_STRING("frames", hub_api_direct_key(2));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_direct_key(3));
    TEST_ASSERT_EQUAL_STRING("?", hub_api_direct_key(-1));

    hub_api_direct_setting_t s;
    /* Nothing set (no card, no control.ini, no [direct]): a show build's defaults, off. */
    memset(&s, 0xff, sizeof s);
    hub_api_direct_resolve(false, 0, 0, (const int[]){DEF, DEF, DEF}, (const int[]){0, 0, 0}, false, 100, 1, &s);
    TEST_ASSERT_FALSE(s.on);
    TEST_ASSERT_EQUAL_UINT(100, s.max_copies);
    TEST_ASSERT_EQUAL_UINT(1, s.frames);
    for (int k = 0; k < HUB_API_DIRECT_KEYS; k++) {
        TEST_ASSERT_EQUAL_UINT(DEF, s.src[k]);
        TEST_ASSERT_EQUAL_INT(0, s.line[k]);
    }
    /* NULL tables count as nothing set; the bench builds' defaults (mcastdirect on, mcastload's cap). */
    hub_api_direct_resolve(false, 0, 0, NULL, NULL, true, 400, 2, &s);
    TEST_ASSERT_TRUE(s.on);
    TEST_ASSERT_EQUAL_UINT(400, s.max_copies);
    TEST_ASSERT_EQUAL_UINT(2, s.frames);
    TEST_ASSERT_EQUAL_UINT(DEF, s.src[0]);

    /* The whole setting from control.ini wins over the build, in both directions. */
    hub_api_direct_resolve(true, 60, 3, (const int[]){SET, SET, SET}, (const int[]){5, 6, 7}, false, 100, 1, &s);
    TEST_ASSERT_TRUE(s.on);
    TEST_ASSERT_EQUAL_UINT(60, s.max_copies);
    TEST_ASSERT_EQUAL_UINT(3, s.frames);
    TEST_ASSERT_EQUAL_UINT(SET, s.src[0]);
    TEST_ASSERT_EQUAL_UINT(SET, s.src[1]);
    TEST_ASSERT_EQUAL_UINT(SET, s.src[2]);
    TEST_ASSERT_EQUAL_INT(5, s.line[0]);
    TEST_ASSERT_EQUAL_INT(6, s.line[1]);
    TEST_ASSERT_EQUAL_INT(7, s.line[2]);
    hub_api_direct_resolve(false, 0, 0, (const int[]){SET, DEF, DEF}, (const int[]){2, 0, 0}, true, 100, 1, &s);
    TEST_ASSERT_FALSE(s.on); /* `on = false` turns the mcastdirect build off */
    TEST_ASSERT_EQUAL_INT(2, s.line[0]);

    /* A refused key takes the build's default and keeps its line; the others are still the file's.
     * hub_storage leaves on false and the numbers 0 for a refused key: never shown. */
    hub_api_direct_resolve(false, 0, 2, (const int[]){BAD, BAD, SET}, (const int[]){2, 3, 4}, true, 100, 1, &s);
    TEST_ASSERT_TRUE(s.on);
    TEST_ASSERT_EQUAL_UINT(100, s.max_copies);
    TEST_ASSERT_EQUAL_UINT(2, s.frames);
    TEST_ASSERT_EQUAL_UINT(BAD, s.src[0]);
    TEST_ASSERT_EQUAL_UINT(BAD, s.src[1]);
    TEST_ASSERT_EQUAL_INT(2, s.line[0]);
    TEST_ASSERT_EQUAL_INT(3, s.line[1]);
    /* A file over 4 KB: all three invalid, line 0. */
    hub_api_direct_resolve(false, 0, 0, (const int[]){BAD, BAD, BAD}, (const int[]){0, 0, 0}, false, 100, 1, &s);
    TEST_ASSERT_FALSE(s.on);
    TEST_ASSERT_EQUAL_UINT(BAD, s.src[2]);
    TEST_ASSERT_EQUAL_INT(0, s.line[2]);

    /* Numbers from outside never leave the table: an unknown source counts as invalid, a default has no
     * line, a negative line is 0, and a "set" 0 is the build's value (info never says 0 copies). */
    hub_api_direct_resolve(true, 0, 0, (const int[]){7, DEF, SET}, (const int[]){-3, 9, -1}, false, 100, 1, &s);
    TEST_ASSERT_FALSE(s.on);
    TEST_ASSERT_EQUAL_UINT(BAD, s.src[0]);
    TEST_ASSERT_EQUAL_INT(0, s.line[0]);
    TEST_ASSERT_EQUAL_INT(0, s.line[1]);
    TEST_ASSERT_EQUAL_UINT(1, s.frames);
    TEST_ASSERT_EQUAL_INT(0, s.line[2]);
}

static void test_direct_status(void)
{
    TEST_ASSERT_FALSE(hub_api_direct_full(true, 0, 100));
    TEST_ASSERT_FALSE(hub_api_direct_full(true, 99, 100));
    TEST_ASSERT_TRUE(hub_api_direct_full(true, 100, 100));
    TEST_ASSERT_TRUE(hub_api_direct_full(true, 101, 100)); /* the cap was lowered on air */
    TEST_ASSERT_FALSE(hub_api_direct_full(false, 100, 100));
    TEST_ASSERT_FALSE(hub_api_direct_full(true, 0, 0)); /* never on: no cap yet */
    TEST_ASSERT_TRUE(hub_api_direct_full(true, 1, 1));

    /* The operator's line, as api_sim's sim_direct.summary() writes it. */
    char buf[80];
    hub_api_direct_t d = {0};
    TEST_ASSERT_EQUAL_STRING("Phone copies are off.", hub_api_direct_text(&d, buf, sizeof buf));
    d = (hub_api_direct_t){.on = true, .port = 5000, .copies = 37, .peak = 52, .cap = 100};
    TEST_ASSERT_EQUAL_STRING("Phones listening: 37 (most 52, room for 100).", hub_api_direct_text(&d, buf, sizeof buf));
    d.copies = 0;
    d.peak = 0;
    TEST_ASSERT_EQUAL_STRING("Phones listening: 0 (most 0, room for 100).", hub_api_direct_text(&d, buf, sizeof buf));
    d.copies = d.peak = 100;
    TEST_ASSERT_EQUAL_STRING("Phones listening: 100 of 100: full; more phones play the shared stream.",
                             hub_api_direct_text(&d, buf, sizeof buf));
    d.copies = d.peak = d.cap = 500; /* the longest line fits 80 bytes */
    TEST_ASSERT_EQUAL_STRING("Phones listening: 500 of 500: full; more phones play the shared stream.",
                             hub_api_direct_text(&d, buf, sizeof buf));
    d.on = false; /* turned off on air: the counters stay, the line says off */
    TEST_ASSERT_EQUAL_STRING("Phone copies are off.", hub_api_direct_text(&d, buf, sizeof buf));
    /* A short buffer is cut, never overrun. */
    char small[12];
    d.on = true;
    hub_api_direct_text(&d, small, sizeof small);
    TEST_ASSERT_EQUAL_STRING("Phones list", small);

    /* The refused save's message fits hub_ctl_result_t.message (128 bytes) and the 40-byte journal words
     * are not involved: it is an answer's text only. */
    TEST_ASSERT_TRUE(strlen(HUB_API_CARD_READ_ONLY_TEXT) < 128);
}

void run_hub_api_tests(void)
{
    RUN_TEST(test_states);
    RUN_TEST(test_error_names_and_http);
    RUN_TEST(test_guard_table);
    RUN_TEST(test_guard_leaving_show_mode);
    RUN_TEST(test_route_check);
    RUN_TEST(test_route_same);
    RUN_TEST(test_profile_routes_and_outputs);
    RUN_TEST(test_build_map);
    RUN_TEST(test_build_map_slots);
    RUN_TEST(test_route_texts);
    RUN_TEST(test_impact);
    RUN_TEST(test_impact_sync);
    RUN_TEST(test_impact_texts);
    RUN_TEST(test_impact_phone);
    RUN_TEST(test_phone_texts);
    RUN_TEST(test_show_names);
    RUN_TEST(test_show_plan);
    RUN_TEST(test_plan_status);
    RUN_TEST(test_phone_air_and_k);
    RUN_TEST(test_phone_streams_twelve);
    RUN_TEST(test_stall_text);
    RUN_TEST(test_stall_follow);
    RUN_TEST(test_load_text);
    RUN_TEST(test_card_check);
    RUN_TEST(test_kind_names);
    RUN_TEST(test_finding_texts);
    RUN_TEST(test_dismissals);
    RUN_TEST(test_findings_from_check);
    RUN_TEST(test_check_end_to_end);
    RUN_TEST(test_cmd_names);
    RUN_TEST(test_err_texts);
    RUN_TEST(test_journal_text);
    RUN_TEST(test_reset_confirm_text);
    RUN_TEST(test_pin_valid_and_equal);
    RUN_TEST(test_pin_lockout);
    RUN_TEST(test_lan_pin_check);
    RUN_TEST(test_venue_names);
    RUN_TEST(test_direct_setting);
    RUN_TEST(test_direct_status);
    run_np_tests(); /* test_np.c: now playing (2026-10-02) */
    run_cc_tests(); /* test_cc.c: captions on phones (2026-10-07) */
    run_lsn_tests(); /* test_lsn.c: listeners, the phones' reports (2026-10-18) */
    run_chain_tests(); /* test_chain.c: latency, channel map, transmitters' slots, kit.ini (2026-10-24) */
    run_cache_tests(); /* test_cache.c: the answer cache (2026-10-26) */
    run_net_tests();   /* test_net.c: the hub's address and restart (2026-10-26) */
    run_stereo_tests(); /* test_stereo.c: stereo, the hub's id and the line out (2026-10-28) */
    run_role_tests();   /* test_role.c: each version's role, the film's original language (2026-10-29) */
    run_panel_tests();  /* test_panel.c: the panel's answer, the change counter, its reads (2026-11-03) */
}
