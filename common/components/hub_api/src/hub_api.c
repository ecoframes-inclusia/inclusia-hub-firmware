/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_api - pure logic of the control API (see hub_api.h, docs/control-api.md).
 * The texts here are the ones tools/api_sim writes: keep both in step.
 */
#include "hub_api.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "hub_api_ram.h"
#include "router_profile.h"

/* ------------------------------------------------------------------------- */
/* States and errors                                                          */
/* ------------------------------------------------------------------------- */

hub_api_state_t hub_api_state(bool show_mode, bool on_air_asked, bool slot_on_air)
{
    if (show_mode) {
        return HUB_API_SHOW;
    }
    return (on_air_asked || slot_on_air) ? HUB_API_ON_AIR : HUB_API_SETUP;
}

const char *hub_api_state_name(hub_api_state_t s)
{
    switch (s) {
        case HUB_API_SETUP:
            return "setup";
        case HUB_API_ON_AIR:
            return "on_air";
        case HUB_API_SHOW:
            return "show";
    }
    return "?";
}

static const struct {
    const char *name;
    int http;
    const char *text; /* hub_api_err_text() */
} ERRORS[] = {
    [HUB_API_OK] = {"OK", 200, ""},
    [HUB_API_ERR_BAD_REQUEST] = {"BAD_REQUEST", 400, "The hub does not understand this request."},
    [HUB_API_ERR_BAD_ARG] = {"BAD_ARG", 400, "A field is out of range."},
    [HUB_API_ERR_PIN_REQUIRED] = {"PIN_REQUIRED", 401, "This change needs the hub PIN."},
    [HUB_API_ERR_PIN_WRONG] = {"PIN_WRONG", 403, "Wrong PIN."},
    [HUB_API_ERR_PIN_NOT_SET] = {"PIN_NOT_SET", 403, "The hub has no PIN: changes over the LAN are off."},
    [HUB_API_ERR_NOT_FOUND] = {"NOT_FOUND", 404, "Not found."},
    [HUB_API_ERR_SHOW_MODE] = {"SHOW_MODE", 409, "Show mode is on: leave show mode first."},
    [HUB_API_ERR_CONFIRM_REQUIRED] = {"CONFIRM_REQUIRED", 409, "On air: confirm first."},
    [HUB_API_ERR_NO_SUGGESTION] = {"NO_SUGGESTION", 409, "There is nothing to apply or dismiss."},
    [HUB_API_ERR_INVALID] = {"INVALID", 422, "The profile is not valid."},
    [HUB_API_ERR_LOCKED_OUT] = {"LOCKED_OUT", 429, "Too many wrong PINs: wait and try again."},
    [HUB_API_ERR_NOT_SUPPORTED] = {"NOT_SUPPORTED", 501, "This hub does not have that feature."},
    [HUB_API_ERR_BUSY] = {"BUSY", 503, "The hub is busy: try again."},
    [HUB_API_ERR_NO_CARD] = {"NO_CARD", 503, "There is no microSD card in the hub."},
    [HUB_API_ERR_FILM_PLAYING] = {"FILM_PLAYING", 409, HUB_API_CC_FILM_TEXT}, /* ADR-0026, 2026-10-07 */
};

#define N_ERRORS (sizeof ERRORS / sizeof ERRORS[0])

const char *hub_api_err_name(hub_api_err_t e)
{
    return (unsigned)e < N_ERRORS ? ERRORS[e].name : "?";
}

int hub_api_err_http(hub_api_err_t e)
{
    return (unsigned)e < N_ERRORS ? ERRORS[e].http : 500;
}

const char *hub_api_err_text(hub_api_err_t e)
{
    return (unsigned)e < N_ERRORS ? ERRORS[e].text : "The hub refused the request.";
}

/* ------------------------------------------------------------------------- */
/* Guards                                                                     */
/* ------------------------------------------------------------------------- */

hub_api_err_t hub_api_guard(hub_api_state_t st, hub_api_action_t act, bool changes, bool confirmed,
                            hub_api_origin_t from, bool *hub_confirm)
{
    const bool show = st == HUB_API_SHOW;
    /* On air (or in show mode, where only STOP gets this far), a change that is heard needs a confirmation. */
    const bool needs_confirm = changes && st != HUB_API_SETUP && !confirmed;
    if (hub_confirm != NULL) {
        *hub_confirm = false;
    }
    switch (act) {
        case HUB_API_ACT_START:
        case HUB_API_ACT_MONITOR_ON:
        case HUB_API_ACT_PROFILE_FILE:
        case HUB_API_ACT_CHAN_MAP:
        case HUB_API_ACT_HUB_ADDRESS:
            return show ? HUB_API_ERR_SHOW_MODE : HUB_API_OK;
        case HUB_API_ACT_STOP:
            return needs_confirm ? HUB_API_ERR_CONFIRM_REQUIRED : HUB_API_OK;
        case HUB_API_ACT_SHOW_ON:
        case HUB_API_ACT_ROUTING_TEST_OFF:
        case HUB_API_ACT_MONITOR_OFF:
        case HUB_API_ACT_DISMISS:
        case HUB_API_ACT_MONITOR_VOLUME:
        case HUB_API_ACT_NOW_PLAYING:
            return HUB_API_OK;
        case HUB_API_ACT_SHOW_OFF:
            if (!show || !changes || from == HUB_API_FROM_TOUCH) {
                return HUB_API_OK; /* the touchscreen's 2 s hold is its confirmation */
            }
            if (hub_confirm == NULL) {
                return HUB_API_ERR_SHOW_MODE; /* a remote caller that cannot wait for the hub */
            }
            *hub_confirm = true;
            return HUB_API_OK;
        case HUB_API_ACT_ROUTING_TEST_ON:
        case HUB_API_ACT_ROUTE:
        case HUB_API_ACT_PROFILE_LOAD:
        case HUB_API_ACT_AURACAST_LATENCY:
        case HUB_API_ACT_RESTART:
            if (show) {
                return HUB_API_ERR_SHOW_MODE;
            }
            return needs_confirm ? HUB_API_ERR_CONFIRM_REQUIRED : HUB_API_OK;
    }
    return HUB_API_ERR_BAD_REQUEST;
}

/* ------------------------------------------------------------------------- */
/* Text helpers                                                               */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *buf;
    size_t len;
    size_t pos;
} text_t;

static void put(text_t *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void put(text_t *t, const char *fmt, ...)
{
    if (t->len == 0 || t->pos >= t->len - 1) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(t->buf + t->pos, t->len - t->pos, fmt, ap);
    va_end(ap);
    if (n > 0) {
        t->pos += (size_t)n < t->len - t->pos ? (size_t)n : t->len - t->pos - 1;
    }
}

static text_t text_start(char *buf, size_t len)
{
    if (len > 0) {
        buf[0] = '\0';
    }
    return (text_t){buf, len, 0};
}

/* ------------------------------------------------------------------------- */
/* Routes                                                                     */
/* ------------------------------------------------------------------------- */

hub_api_err_t hub_api_route_check(int ch, int ch2, uint8_t in_channels, hub_api_route_t *out)
{
    const int n = in_channels < ROUTER_MAX_IN_CH_ALL ? in_channels : ROUTER_MAX_IN_CH_ALL; /* 16 since hub16 */
    if (ch < -1 || ch >= n || ch2 < -1 || ch2 >= n) {
        return HUB_API_ERR_BAD_ARG;
    }
    if (ch < 0) {
        *out = HUB_API_ROUTE_SILENCE;
        return HUB_API_OK;
    }
    if (ch2 == ch) {
        return HUB_API_ERR_BAD_ARG;
    }
    *out = (hub_api_route_t){(int8_t)ch, (int8_t)ch2};
    return HUB_API_OK;
}

bool hub_api_route_same(hub_api_route_t a, hub_api_route_t b)
{
    if (a.ch < 0 || b.ch < 0) {
        return a.ch < 0 && b.ch < 0;
    }
    if (a.ch2 < 0 || b.ch2 < 0) {
        return a.ch2 < 0 && b.ch2 < 0 && a.ch == b.ch;
    }
    return (a.ch == b.ch && a.ch2 == b.ch2) || (a.ch == b.ch2 && a.ch2 == b.ch); /* (a + b) / 2 == (b + a) / 2 */
}

int hub_api_output_of(const show_profile_t *p, int index)
{
    if (index < 0 || index >= SHOW_MAX_BROADCASTS) {
        return -1;
    }
    const show_broadcast_t *b = &p->bcast[index];
    int bus = b->board - 'A';
    if (!b->enabled || bus < 0 || bus >= ROUTER_BUSES || b->slot >= ROUTER_SIDES) {
        return -1;
    }
    return bus * ROUTER_SIDES + b->slot;
}

int hub_api_broadcast_of_output(const show_profile_t *p, int output)
{
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        if (output >= 0 && hub_api_output_of(p, i) == output) {
            return i;
        }
    }
    return -1;
}

void hub_api_profile_routes(const show_profile_t *p, uint8_t in_channels, hub_api_route_t routes[SHOW_MAX_BROADCASTS])
{
    router_map_t m;
    router_map_from_profile(p, in_channels, &m);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        int k = hub_api_output_of(p, i);
        routes[i] = HUB_API_ROUTE_SILENCE;
        if (k < 0) {
            continue;
        }
        const int bus = k / ROUTER_SIDES, side = k % ROUTER_SIDES;
        const int8_t s = m.src[bus][side];
        if (s < 0) {
            continue;
        }
        routes[i].ch = s;
        routes[i].ch2 = m.mix[bus][side] ? m.src2[bus][side] : (int8_t)-1;
    }
}

bool hub_api_build_map(const show_profile_t *p, uint8_t in_channels,
                       const hub_api_route_t routes[SHOW_MAX_BROADCASTS], router_map_t *out)
{
    bool ok = router_map_from_profile(p, in_channels, out);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        int k = hub_api_output_of(p, i);
        if (k < 0) {
            continue;
        }
        const int bus = k / ROUTER_SIDES, side = k % ROUTER_SIDES;
        const hub_api_route_t r = routes[i];
        out->src[bus][side] = r.ch < 0 ? (int8_t)ROUTER_SILENCE : r.ch;
        out->mix[bus][side] = r.ch >= 0 && r.ch2 >= 0;
        out->src2[bus][side] = out->mix[bus][side] ? r.ch2 : (int8_t)0;
    }
    return ok;
}

/* Buses of 4 slots (s31tdm, 2026-10-24). The router's slots 2-3 exist only with p4-audio/s31tdm's router.h. */
#ifdef ROUTER_TDM_SLOTS
#define HAVE_BUS_SLOTS 1
#else
#define HAVE_BUS_SLOTS 0
#endif

/* The slots a bus carries in this map: 4 only when asked for and the router has them. */
static unsigned bus_slots_used(uint8_t bus_slots)
{
    return HAVE_BUS_SLOTS && bus_slots >= 4 ? 4u : (unsigned)ROUTER_SIDES;
}

bool hub_api_slot_of(const show_profile_t *p, int index, uint8_t bus_slots, int *bus, int *slot)
{
    if (index < 0 || index >= SHOW_MAX_BROADCASTS) {
        return false;
    }
    const show_broadcast_t *b = &p->bcast[index];
    const int k = b->board - 'A';
    if (!b->enabled || k < 0 || k >= ROUTER_BUSES || b->slot >= bus_slots_used(bus_slots)) {
        return false;
    }
    *bus = k;
    *slot = b->slot;
    return true;
}

static bool map_from_profile(const show_profile_t *p, uint8_t in_channels, uint8_t bus_slots, router_map_t *m)
{
#if HAVE_BUS_SLOTS
    return router_map_from_profile_slots(p, in_channels, bus_slots, m);
#else
    (void)bus_slots;
    return router_map_from_profile(p, in_channels, m);
#endif
}

void hub_api_profile_routes_slots(const show_profile_t *p, uint8_t in_channels, uint8_t bus_slots,
                                  hub_api_route_t routes[SHOW_MAX_BROADCASTS])
{
    router_map_t m;
    map_from_profile(p, in_channels, bus_slots, &m);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        int bus, slot;
        routes[i] = HUB_API_ROUTE_SILENCE;
        if (!hub_api_slot_of(p, i, bus_slots, &bus, &slot)) {
            continue;
        }
        if (slot < ROUTER_SIDES) {
            if (m.src[bus][slot] >= 0) {
                routes[i].ch = m.src[bus][slot];
                routes[i].ch2 = m.mix[bus][slot] ? m.src2[bus][slot] : (int8_t)-1;
            }
            continue;
        }
#if HAVE_BUS_SLOTS
        const int j = slot - ROUTER_SIDES;
        if (m.hi_on[bus][j] && m.hi_src[bus][j] >= 0) {
            routes[i].ch = m.hi_src[bus][j];
            routes[i].ch2 = m.hi_mix[bus][j] ? m.hi_src2[bus][j] : (int8_t)-1;
        }
#endif
    }
}

bool hub_api_build_map_slots(const show_profile_t *p, uint8_t in_channels, uint8_t bus_slots,
                             const hub_api_route_t routes[SHOW_MAX_BROADCASTS], router_map_t *out)
{
    const bool ok = map_from_profile(p, in_channels, bus_slots, out);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        int bus, slot;
        if (!hub_api_slot_of(p, i, bus_slots, &bus, &slot)) {
            continue;
        }
        const hub_api_route_t r = routes[i];
        if (slot < ROUTER_SIDES) {
            out->src[bus][slot] = r.ch < 0 ? (int8_t)ROUTER_SILENCE : r.ch;
            out->mix[bus][slot] = r.ch >= 0 && r.ch2 >= 0;
            out->src2[bus][slot] = out->mix[bus][slot] ? r.ch2 : (int8_t)0;
            continue;
        }
#if HAVE_BUS_SLOTS
        const int j = slot - ROUTER_SIDES;
        out->hi_on[bus][j] = r.ch >= 0;
        out->hi_src[bus][j] = r.ch < 0 ? (int8_t)ROUTER_SILENCE : r.ch;
        out->hi_mix[bus][j] = r.ch >= 0 && r.ch2 >= 0;
        out->hi_src2[bus][j] = out->hi_mix[bus][j] ? r.ch2 : (int8_t)0;
#endif
    }
    return ok;
}

/* "USB 3" / "USB 3+4", without the "(mono mix)". */
static void put_channels(text_t *t, hub_api_route_t r)
{
    if (r.ch2 < 0) {
        put(t, "USB %d", r.ch + 1);
    } else {
        int lo = r.ch < r.ch2 ? r.ch : r.ch2, hi = r.ch < r.ch2 ? r.ch2 : r.ch;
        put(t, "USB %d+%d", lo + 1, hi + 1);
    }
}

static void put_route(text_t *t, hub_api_route_t r)
{
    if (r.ch < 0) {
        put(t, "silence");
        return;
    }
    put_channels(t, r);
    if (r.ch2 >= 0) {
        put(t, " (mono mix)");
    }
}

const char *hub_api_route_text(hub_api_route_t r, char *buf, size_t len)
{
    text_t t = text_start(buf, len);
    put_route(&t, r);
    return buf;
}

const char *hub_api_route_confirm_text(const char *name, hub_api_route_t r, char *buf, size_t len)
{
    text_t t = text_start(buf, len);
    if (r.ch < 0) {
        put(&t, "%s will be silent.", name);
    } else {
        put(&t, "%s will carry ", name);
        put_route(&t, r);
        put(&t, ".");
    }
    return buf;
}

/* ------------------------------------------------------------------------- */
/* Profiles                                                                   */
/* ------------------------------------------------------------------------- */

static bool mcast_same(const show_multicast_t *a, const show_multicast_t *b)
{
    if (a->enabled != b->enabled || a->sap != b->sap || a->double_send != b->double_send) {
        return false;
    }
    for (int g = 0; g < SHOW_MAX_MCAST_GROUPS; g++) {
        if (memcmp(a->group[g].ip, b->group[g].ip, 4) != 0 || a->group[g].port != b->group[g].port) {
            return false;
        }
    }
    return true;
}

/* The keys whose Applies entry is `bcast` (everything but usb_channel and mix_with). */
static bool bcast_keys_same(const show_broadcast_t *a, const show_broadcast_t *b)
{
    return a->enabled == b->enabled && strcmp(a->name, b->name) == 0 && strcmp(a->lang, b->lang) == 0 &&
           strcmp(a->program_info, b->program_info) == 0 && strcmp(a->preset, b->preset) == 0 && a->rtn == b->rtn &&
           a->board == b->board && a->slot == b->slot && a->encrypted == b->encrypted &&
           strcmp(a->broadcast_code, b->broadcast_code) == 0 && a->broadcast_id == b->broadcast_id;
}

static hub_api_route_t phone_route(const show_phone_stream_t *ph)
{
    return (hub_api_route_t){.ch = (int8_t)ph->usb_channel, .ch2 = ph->mix ? (int8_t)ph->mix_with : (int8_t)-1};
}

#ifdef SHOW_HAS_STEREO
/* A version turns mono or stereo with its pair, and nothing else of its route moves (control-api.md "The plan rule in
 * show mode"): the left channel stays, the stereo side is a pair, the mono side plays the left alone or that pair's
 * mix. As the Show Player writes it: `mix_with` = `usb_channel` + 1 and `stereo = 1` added or removed together. */
static bool stereo_flip_with_pair(bool st_a, uint8_t ch_a, bool mix_a, uint8_t with_a, bool st_b, uint8_t ch_b,
                                  bool mix_b, uint8_t with_b)
{
    if (st_a == st_b || ch_a != ch_b) {
        return false;
    }
    const bool mix_s = st_a ? mix_a : mix_b, mix_m = st_a ? mix_b : mix_a;
    const uint8_t with_s = st_a ? with_a : with_b, with_m = st_a ? with_b : with_a;
    return show_stereo_pair_ok(ch_a, mix_s, with_s) && (!mix_m || with_m == with_s);
}
#endif

unsigned hub_api_profile_phone_changes(const show_profile_t *old, const show_profile_t *neu)
{
    unsigned mask = 0;
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        const show_phone_stream_t *a = &old->phone[i], *b = &neu->phone[i];
        if (!a->enabled && !b->enabled) {
            continue;
        }
        if (a->enabled != b->enabled || strcmp(a->name, b->name) != 0 || strcmp(a->lang, b->lang) != 0 ||
            strcmp(a->program_info, b->program_info) != 0) {
            mask |= 1u << i;
        }
#ifdef SHOW_HAS_STEREO
        if (a->stereo != b->stereo) { /* re-announced (its SDP's sprop-stereo; show-profile.md Applies `phone`) */
            mask |= 1u << i;
        }
#endif
    }
    return mask;
}

bool hub_api_phone_streams_in_use(const show_profile_t *p)
{
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        if (show_profile_phone_in_use(p, i)) {
            return true;
        }
    }
    return false;
}

show_mcast_group_t hub_api_phone_group(const show_profile_t *p, int i)
{
    show_mcast_group_t g = {{0, 0, 0, 0}, 0};
    if (i < 0 || i >= SHOW_MAX_PHONE_STREAMS_ALL) {
        return g;
    }
    g = p->phone[i].group;
    static const uint8_t zero[4] = {0, 0, 0, 0};
    if (g.port == 0 && memcmp(g.ip, zero, 4) == 0) {
        /* show_profile's default plan, streams 5..16 */
        g.ip[0] = 239;
        g.ip[1] = 255;
        g.ip[2] = 10;
        g.ip[3] = (uint8_t)(5 + i);
        g.port = (uint16_t)(5012 + 2 * i);
    }
    return g;
}

const char *hub_api_phone_air_name(hub_api_phone_air_t a)
{
    switch (a) {
        case HUB_API_PHONE_OFF:
            return "off";
        case HUB_API_PHONE_WAITING:
            return "waiting";
        case HUB_API_PHONE_ON_AIR:
            return "on_air";
    }
    return "?";
}

unsigned hub_api_profile_impact(const show_profile_t *old, const show_profile_t *neu, uint8_t in_channels,
                                unsigned *restarts)
{
    unsigned impact = 0, rs = 0;
    if (strcmp(old->name, neu->name) != 0 || old->mode != neu->mode) {
        impact |= HUB_API_IMPACT_LIVE;
    }
    if (old->extra_delay_ms != neu->extra_delay_ms) {
        impact |= HUB_API_IMPACT_AUDIO;
    }
    if (old->presentation_ms != neu->presentation_ms) {
        impact |= HUB_API_IMPACT_SYNC; /* every path re-times at once (show-profile.md Applies `sync`) */
    }
    if (!hub_api_line_out_same(old, neu)) {
        impact |= HUB_API_IMPACT_AUDIO; /* [line_out] (2026-11-04): only the hall's speakers hear it */
    }
#ifdef SHOW_HUB_ENCODE_MAX /* contract/show-profile-plan: [multicast] hub_encode_max, quality (Applies `encode`) */
    if (old->mcast_hub_encode_max != neu->mcast_hub_encode_max || old->mcast_quality_kbps != neu->mcast_quality_kbps) {
        impact |= HUB_API_IMPACT_ENCODE;
    }
#endif
#ifdef SHOW_UI_LANG_MAX /* contract/show-profile-plan: [show] ui_lang, the touchscreen's language (Applies `live`) */
    if (strcmp(old->ui_lang, neu->ui_lang) != 0) {
        impact |= HUB_API_IMPACT_LIVE;
    }
#endif
#ifdef SHOW_HAS_ROLE /* Applies `announce`: nothing heard, the stream announced again (reported as `live`) */
    if (strcmp(old->original_lang, neu->original_lang) != 0) {
        impact |= HUB_API_IMPACT_LIVE;
    }
#endif
    bool all = old->tx_power_dbm != neu->tx_power_dbm;
#ifdef SHOW_HAS_STEREO /* show-profile.md "What a change interrupts" (ADR-0036): the worst case, every board */
    all = all || old->auracast_layout != neu->auracast_layout;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *a = &old->bcast[i], *b = &neu->bcast[i];
        if ((a->enabled || b->enabled) && a->stereo != b->stereo) {
            if (neu->auracast_layout == SHOW_AURACAST_LAYOUT_S) {
                all = true;
            } else {
                impact |= HUB_API_IMPACT_PHONE; /* layout A: only its phone stream is announced again */
            }
        }
    }
#endif
    if (all) {
        impact |= HUB_API_IMPACT_ALL;
        for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
            if (neu->bcast[i].enabled) {
                rs |= 1u << i;
            }
        }
    }
    hub_api_route_t ro[SHOW_MAX_BROADCASTS], rn[SHOW_MAX_BROADCASTS];
    hub_api_profile_routes(old, in_channels, ro);
    hub_api_profile_routes(neu, in_channels, rn);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *a = &old->bcast[i], *b = &neu->bcast[i];
        if (!a->enabled && !b->enabled) {
            continue;
        }
        if (!bcast_keys_same(a, b)) {
            impact |= HUB_API_IMPACT_BCAST;
            rs |= 1u << i;
        }
        if (!hub_api_route_same(ro[i], rn[i])) {
            impact |= HUB_API_IMPACT_AUDIO;
        }
#ifdef SHOW_HAS_ROLE
        if (a->role != b->role) {
            impact |= HUB_API_IMPACT_LIVE;
        }
#endif
    }
    if (!mcast_same(&old->mcast, &neu->mcast)) {
        impact |= HUB_API_IMPACT_MCAST;
    }
    /* Phone-only streams (ADR-0019): the keys of Applies `phone`, then their routes and groups. */
    if (hub_api_profile_phone_changes(old, neu) != 0) {
        impact |= HUB_API_IMPACT_PHONE;
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        const show_phone_stream_t *a = &old->phone[i], *b = &neu->phone[i];
        if (!a->enabled && !b->enabled) {
            continue;
        }
        bool route_is_phone = false;
#ifdef SHOW_HAS_STEREO /* a stream that turns stereo with its pair is `phone` (only its phones hear of it) */
        route_is_phone = stereo_flip_with_pair(a->stereo, a->usb_channel, a->mix, a->mix_with, b->stereo, b->usb_channel,
                                               b->mix, b->mix_with);
#endif
        if (a->enabled && b->enabled && !route_is_phone && !hub_api_route_same(phone_route(a), phone_route(b))) {
            impact |= HUB_API_IMPACT_AUDIO; /* starting or stopping one is `phone`, not a route change */
        }
#ifdef SHOW_HAS_ROLE
        if (a->role != b->role) {
            impact |= HUB_API_IMPACT_LIVE;
        }
#endif
        const show_mcast_group_t ga = hub_api_phone_group(old, i), gb = hub_api_phone_group(neu, i);
        if (memcmp(ga.ip, gb.ip, 4) != 0 || ga.port != gb.port) {
            impact |= HUB_API_IMPACT_MCAST;
        }
    }
    if (restarts != NULL) {
        *restarts = rs;
    }
    return impact;
}

const char *hub_api_impact_names(unsigned impact, char *buf, size_t len)
{
    static const char *const names[] = {"live", "audio", "bcast", "all", "mcast", "sync", "phone", "encode"};
    text_t t = text_start(buf, len);
    const char *sep = "";
    for (unsigned k = 0; k < sizeof names / sizeof names[0]; k++) {
        if (impact & (1u << k)) {
            put(&t, "%s%s", sep, names[k]);
            sep = ",";
        }
    }
    return buf;
}

/* The names of the broadcasts in mask: "A", "A and B", "A, B and C". Returns how many. */
static int put_names(text_t *t, const show_profile_t *p, unsigned mask)
{
    int n = 0, total = 0;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        total += (mask >> i) & 1u;
    }
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        if (!((mask >> i) & 1u)) {
            continue;
        }
        n++;
        put(t, "%s%s", n == 1 ? "" : (n == total ? " and " : ", "), p->bcast[i].name);
    }
    return total;
}

const char *hub_api_impact_confirm_text(const show_profile_t *neu, unsigned impact, unsigned restarts, char *buf,
                                        size_t len)
{
    text_t t = text_start(buf, len);
    if ((restarts & ((1u << SHOW_MAX_BROADCASTS) - 1u)) != 0) {
        put(&t, "Applying restarts ");
        put_names(&t, neu, restarts);
        put(&t, ": their listeners lose sound for a few seconds.");
    } else if (impact & HUB_API_IMPACT_SYNC) {
        put(&t, "%s", HUB_API_SYNC_CONFIRM_TEXT);
    } else if (impact & HUB_API_IMPACT_AUDIO) {
        put(&t, "Applying changes what the broadcasts carry.");
    } else if (impact & HUB_API_IMPACT_MCAST) {
        put(&t, "Applying changes the phone streams (from the next start).");
    } else if (impact & HUB_API_IMPACT_PHONE) {
        put(&t, "%s", HUB_API_PHONE_CONFIRM_TEXT);
    } else if (impact & HUB_API_IMPACT_ENCODE) {
        put(&t, "%s", HUB_API_ENCODE_CONFIRM_TEXT);
    }
    return buf;
}

const char *hub_api_phone_confirm_text(const show_profile_t *neu, unsigned phones, char *buf, size_t len)
{
    text_t t = text_start(buf, len);
    int total = 0, n = 0;
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        total += (phones >> i) & 1u;
    }
    if (total == 0) {
        put(&t, "%s", HUB_API_PHONE_CONFIRM_TEXT);
        return buf;
    }
    put(&t, "Applying updates ");
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        if (!((phones >> i) & 1u)) {
            continue;
        }
        n++;
        put(&t, "%s", n == 1 ? "" : (n == total ? " and " : ", "));
        if (neu->phone[i].name[0] != '\0') {
            put(&t, "%s", neu->phone[i].name);
        } else {
            put(&t, "phone stream %d", i + 1);
        }
    }
    put(&t, " on the phones: no Auracast broadcast restarts; phones playing a stream that is switched off lose it.");
    return buf;
}

/* ------------------------------------------------------------------------- */
/* Names between films in show mode (U16)                                     */
/* ------------------------------------------------------------------------- */

bool hub_api_profile_names_only(const show_profile_t *old, const show_profile_t *neu, uint8_t in_channels)
{
    static HUB_API_EXT_BSS show_profile_t t; /* in PSRAM (hub_api_ram.h); callers hold hub_ctl's lock, or are tests */
    t = *neu;
    t.mode = old->mode; /* in show mode the file's mode is not taken: the hub stays in show mode */
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        memcpy(t.bcast[i].name, old->bcast[i].name, sizeof t.bcast[i].name);
        memcpy(t.bcast[i].lang, old->bcast[i].lang, sizeof t.bcast[i].lang);
        memcpy(t.bcast[i].program_info, old->bcast[i].program_info, sizeof t.bcast[i].program_info);
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        memcpy(t.phone[i].name, old->phone[i].name, sizeof t.phone[i].name);
        memcpy(t.phone[i].lang, old->phone[i].lang, sizeof t.phone[i].lang);
        memcpy(t.phone[i].program_info, old->phone[i].program_info, sizeof t.phone[i].program_info);
    }
#ifdef SHOW_UI_LANG_MAX /* the touchscreen's language counts with the names (screen's question, 2026-10-06) */
    memcpy(t.ui_lang, old->ui_lang, sizeof t.ui_lang);
#endif
#ifdef SHOW_HAS_ROLE /* each version's role and the film's language count with the names (Applies `announce`) */
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        t.bcast[i].role = old->bcast[i].role;
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        t.phone[i].role = old->phone[i].role;
    }
    memcpy(t.original_lang, old->original_lang, sizeof t.original_lang);
#endif
    return hub_api_profile_impact(old, &t, in_channels, NULL) == 0;
}

bool hub_api_usb_sound(bool stream_running, const float *hold_dbfs, int channels)
{
    if (!stream_running || hold_dbfs == NULL) {
        return false;
    }
    for (int c = 0; c < channels; c++) {
        if (hold_dbfs[c] >= HUB_API_SHOW_SOUND_DBFS) {
            return true;
        }
    }
    return false;
}

void hub_api_quiet_feed(hub_api_quiet_t *q, uint64_t now_ms, bool sound)
{
    if (sound) {
        q->heard = true;
        q->last_ms = now_ms;
    }
}

uint64_t hub_api_quiet_ms(const hub_api_quiet_t *q, uint64_t now_ms)
{
    if (!q->heard) {
        return now_ms;
    }
    return now_ms > q->last_ms ? now_ms - q->last_ms : 0;
}

hub_api_show_names_t hub_api_show_names_check(const show_profile_t *old, const show_profile_t *neu, uint8_t in_channels,
                                              const hub_api_np_t *np, uint64_t now_ms, uint64_t quiet_ms)
{
    if (!hub_api_profile_plan_only(old, neu, in_channels)) { /* names, and the film's audio plan since 2026-10-06 */
        return HUB_API_SHOW_NAMES_NOT_ONLY;
    }
    return hub_api_film_check(np, now_ms, quiet_ms);
}

hub_api_show_names_t hub_api_film_check(const hub_api_np_t *np, uint64_t now_ms, uint64_t quiet_ms)
{
    hub_api_np_view_t v;
    if (np != NULL && hub_api_np_view(np, now_ms, &v)) { /* a stale report counts by its last state */
        switch (v.r.state) {
            case HUB_API_NP_OFF:
            case HUB_API_NP_STOPPED:
            case HUB_API_NP_HOLDING:
                break;
            case HUB_API_NP_ARMED:
                if (v.r.countdown_ms < HUB_API_SHOW_ARMED_MIN_MS) {
                    return HUB_API_SHOW_NAMES_FILM; /* about to start, or late */
                }
                break;
            default: /* playing, paused, blackout */
                return HUB_API_SHOW_NAMES_FILM;
        }
    }
    if (quiet_ms < HUB_API_SHOW_QUIET_MS) {
        return HUB_API_SHOW_NAMES_SOUND;
    }
    return HUB_API_SHOW_NAMES_OK;
}

const char *hub_api_show_names_rule(hub_api_show_names_t r)
{
    switch (r) {
        case HUB_API_SHOW_NAMES_NOT_ONLY:
            return "names_only";
        case HUB_API_SHOW_NAMES_FILM:
            return "film";
        case HUB_API_SHOW_NAMES_SOUND:
            return "sound";
        default:
            return "";
    }
}

const char *hub_api_show_names_text(hub_api_show_names_t r)
{
    switch (r) {
        case HUB_API_SHOW_NAMES_NOT_ONLY:
            return "Show mode is on: only names, languages and program info can change; leave show mode first.";
        case HUB_API_SHOW_NAMES_FILM:
            return "Show mode is on: names change only between films, and a film plays or starts within 10 s.";
        case HUB_API_SHOW_NAMES_SOUND:
            return "Show mode is on: names change only between films, and the USB input carries sound.";
        default:
            return "";
    }
}

/* ------------------------------------------------------------------------- */
/* The film audio plan and laptop-encoded streams (ADR-0023, ADR-0025)        */
/* ------------------------------------------------------------------------- */

bool hub_api_profile_plan_only(const show_profile_t *old, const show_profile_t *neu, uint8_t in_channels)
{
    static HUB_API_EXT_BSS show_profile_t t; /* in PSRAM (hub_api_ram.h); callers hold hub_ctl's lock, or are tests */
    t = *neu;
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        if (old->phone[i].enabled || neu->phone[i].enabled) {
            /* the group of a stream sent before or after stays (a streamed stream's group needs a restart) */
            const show_mcast_group_t ga = hub_api_phone_group(old, i), gb = hub_api_phone_group(neu, i);
            if (memcmp(ga.ip, gb.ip, 4) != 0 || ga.port != gb.port) {
                return false;
            }
        }
        /* on or off is the plan's; with it off on one side, its route is not compared either (Applies) */
        t.phone[i].enabled = old->phone[i].enabled;
#ifdef SHOW_HAS_STEREO /* mono or stereo is the plan's, between films, with its pair (ADR-0036 point 4) */
        const show_phone_stream_t *a = &old->phone[i], *b = &neu->phone[i];
        if (stereo_flip_with_pair(a->stereo, a->usb_channel, a->mix, a->mix_with, b->stereo, b->usb_channel, b->mix,
                                  b->mix_with)) {
            t.phone[i].mix = a->mix;
            t.phone[i].mix_with = a->mix_with;
        }
        t.phone[i].stereo = a->stereo;
#endif
    }
#ifdef SHOW_HAS_STEREO /* a broadcast's too under layout A, where only its phone stream changes; under S its board
                          restarts (`all`: not the plan's) */
    if (old->auracast_layout == SHOW_AURACAST_LAYOUT_A && neu->auracast_layout == SHOW_AURACAST_LAYOUT_A) {
        for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
            const show_broadcast_t *a = &old->bcast[i], *b = &neu->bcast[i];
            if (stereo_flip_with_pair(a->stereo, a->usb_channel, a->mix, a->mix_with, b->stereo, b->usb_channel, b->mix,
                                      b->mix_with)) {
                t.bcast[i].mix = a->mix;
                t.bcast[i].mix_with = a->mix_with;
            }
            t.bcast[i].stereo = a->stereo;
        }
    }
#endif
#ifdef SHOW_HUB_ENCODE_MAX /* contract/show-profile-plan: [multicast] hub_encode_max and quality are the plan's */
    t.mcast_hub_encode_max = old->mcast_hub_encode_max;
    t.mcast_quality_kbps = old->mcast_quality_kbps;
#endif
#ifdef SHOW_HAS_LINE_OUT /* the hall's source and level are the film's plan: between films only (2026-11-04) */
    t.line_out = old->line_out;
#endif
    return hub_api_profile_names_only(old, &t, in_channels); /* ... which puts back ui_lang with the names */
}

const char *hub_api_show_taken_rule(const show_profile_t *old, const show_profile_t *neu, uint8_t in_channels)
{
    return hub_api_profile_names_only(old, neu, in_channels) ? "names" : "plan";
}

const char *hub_api_stream_source_name(int source)
{
    static const char *const names[] = {"off", "hub", "laptop", "none", "encoder"};
    return source >= 0 && source < (int)(sizeof names / sizeof names[0]) ? names[source] : "?";
}

const char *hub_api_stream_health_name(int health)
{
    static const char *const names[] = {"ok", "waiting", "late", "missing", "unmapped", "overload"};
    return health >= 0 && health < (int)(sizeof names / sizeof names[0]) ? names[health] : "?";
}

const char *hub_api_laptop_key_hex(const uint8_t key[16], char out[33])
{
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 16; i++) {
        out[2 * i] = hex[key[i] >> 4];
        out[2 * i + 1] = hex[key[i] & 0x0F];
    }
    out[32] = '\0';
    return out;
}

hub_api_laptop_state_t hub_api_laptop_state(bool on, bool present, bool placed)
{
    if (!on) {
        return HUB_API_LAPTOP_OFF;
    }
    if (!present) {
        return HUB_API_LAPTOP_WAITING;
    }
    return placed ? HUB_API_LAPTOP_OK : HUB_API_LAPTOP_UNMAPPED;
}

const char *hub_api_laptop_state_name(int state)
{
    static const char *const names[] = {"off", "waiting", "unmapped", "ok"};
    return state >= 0 && state < (int)(sizeof names / sizeof names[0]) ? names[state] : "?";
}

const char *hub_api_plan_reason_name(int reason)
{
    static const char *const names[] = {"build", "cpu", "airtime", "forced"};
    return reason >= 0 && reason < (int)(sizeof names / sizeof names[0]) ? names[reason] : "?";
}

const char *hub_api_plan_quality_name(unsigned quality_kbps)
{
    switch (quality_kbps) {
        case 0:
            return "auto";
        case 64:
            return "64";
        case 96:
            return "96";
        case 128:
            return "128";
        default:
            return "?";
    }
}

void hub_api_plan_count_card(const hub_api_stream_src_t *src, int n, hub_api_plan_t *plan, hub_api_plan_card_t *card)
{
    plan->streams = plan->hub_encoded = plan->laptop_encoded = plan->quiet = 0;
    card->card_encoded = 0;
    for (int i = 0; i < n; i++) {
        switch (src[i].source) {
            case HUB_API_SOURCE_HUB:
                plan->hub_encoded++;
                break;
            case HUB_API_SOURCE_LAPTOP:
                plan->laptop_encoded++;
                break;
            case HUB_API_SOURCE_ENCODER:
                card->card_encoded++;
                break;
            case HUB_API_SOURCE_NONE:
                plan->quiet++;
                break;
            default:
                continue;
        }
        plan->streams++;
    }
}

void hub_api_plan_count(const hub_api_stream_src_t *src, int n, hub_api_plan_t *plan)
{
    hub_api_plan_card_t card;
    hub_api_plan_count_card(src, n, plan, &card); /* a card stream counts into streams only */
}

uint8_t hub_api_plan_planned(const show_profile_t *p, bool phone_streams_on)
{
    if (!phone_streams_on) {
        return 0;
    }
    uint8_t n = 0;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        n += p->bcast[i].enabled ? 1 : 0;
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        n += p->phone[i].enabled ? 1 : 0;
    }
    return n;
}

const char *hub_api_encoder_state_name(int state)
{
    static const char *const names[] = {"absent", "identifying", "up", "lost"};
    return state >= 0 && state < (int)(sizeof names / sizeof names[0]) ? names[state] : "?";
}

hub_api_encoder_state_t hub_api_encoder_state(bool registered, bool up, bool adopted, uint32_t losses)
{
    if (adopted) {
        return HUB_API_ENCODER_UP;
    }
    if (losses != 0 && !up) {
        return HUB_API_ENCODER_LOST;
    }
    return registered || up ? HUB_API_ENCODER_IDENTIFYING : HUB_API_ENCODER_ABSENT;
}

const char *hub_api_plan_text(const hub_api_plan_t *plan, char *buf, size_t len)
{
    return hub_api_plan_text_card(plan, NULL, buf, len);
}

const char *hub_api_plan_text_card(const hub_api_plan_t *plan, const hub_api_plan_card_t *card, char *buf, size_t len)
{
    static const char *const why[] = {"this firmware's fixed rate", "by stream count", "airtime guard",
                                      "set in the profile"};
    text_t t = text_start(buf, len);
    if (plan->streams == 0) {
        put(&t, "No phone streams.");
        return buf;
    }
    const unsigned on_card = card != NULL ? card->card_encoded : 0;
    /* The rate the plan's streams run at: the card's while only the card encodes (the hub's encoders are idle). */
    const unsigned kbps = plan->hub_encoded == 0 && on_card != 0 && card->card_kbps != 0 ? card->card_kbps
                                                                                         : plan->bitrate_kbps;
    put(&t, "%u phone stream%s - %u kbit/s (%s)", (unsigned)plan->streams, plan->streams == 1 ? "" : "s", kbps,
        (size_t)plan->reason < sizeof why / sizeof why[0] ? why[plan->reason] : "?");
    if (on_card != 0) { /* only the kinds that have streams */
        const char *sep = "; ";
        if (plan->hub_encoded != 0) {
            put(&t, "%s%u by the hub", sep, (unsigned)plan->hub_encoded);
            sep = ", ";
        }
        if (plan->laptop_encoded != 0) {
            put(&t, "%s%u by the laptop", sep, (unsigned)plan->laptop_encoded);
            sep = ", ";
        }
        put(&t, "%s%u by the encoder card", sep, on_card);
        if (plan->quiet != 0) {
            put(&t, ", %u quiet: no laptop frames", (unsigned)plan->quiet);
        }
    } else if (plan->laptop_encoded != 0 || plan->quiet != 0) {
        put(&t, "; %u by the hub", (unsigned)plan->hub_encoded);
        if (plan->laptop_encoded != 0) {
            put(&t, ", %u by the laptop", (unsigned)plan->laptop_encoded);
        }
        if (plan->quiet != 0) {
            put(&t, ", %u quiet: no laptop frames", (unsigned)plan->quiet);
        }
    }
    put(&t, ".");
    return buf;
}

hub_api_phone_air_t hub_api_phone_air(bool enabled, bool running, bool link_up, bool sent, bool start_failed)
{
    if (!enabled) {
        return HUB_API_PHONE_OFF;
    }
    return running && link_up && sent && !start_failed ? HUB_API_PHONE_ON_AIR : HUB_API_PHONE_WAITING;
}

uint8_t hub_api_profile_hub_encode_max(const show_profile_t *p)
{
#ifdef SHOW_HUB_ENCODE_MAX /* contract/show-profile-plan: [multicast] hub_encode_max, 0 = the build's */
    return p->mcast_hub_encode_max;
#else
    (void)p;
    return 0;
#endif
}

/* ------------------------------------------------------------------------- */
/* The audio task's health (ADR-0028 point 2)                                 */
/* ------------------------------------------------------------------------- */

static void put_cause(text_t *t, const hub_api_block_t *b)
{
    const char *c = b->cause != NULL ? b->cause : "none";
    put(t, "%s", c);
    if (strcmp(c, "taps") == 0 && b->tap != NULL && strcmp(b->tap, "none") != 0) {
        put(t, ": %s", b->tap);
    }
}

const char *hub_api_stall_text(const hub_api_stall_t *s, char *buf, size_t len)
{
    text_t t = text_start(buf, len);
    if (s->blocks_per_s == 0) {
        put(&t, "Audio: not measured yet.");
        return buf;
    }
    if (s->blocks_per_s < HUB_API_STALL_BEHIND_BLOCKS) {
        if (hub_api_stall_alarm(s)) {
            put(&t, "Audio: BEHIND real time (%u blocks a second): every output breaks up; cause ",
                (unsigned)s->blocks_per_s);
        } else { /* a slow second the DMA's cushion covered (2026-11-05): a note, not the alarm */
            put(&t, "Audio: slow for a moment (%u blocks a second); the output buffers covered it; cause ",
                (unsigned)s->blocks_per_s);
        }
        put_cause(&t, s->now.block_us != 0 ? &s->now : &s->worst);
        put(&t, ".");
        return buf;
    }
    const uint32_t ms10 = (s->worst.block_us + 50u) / 100u; /* tenths of a ms */
    put(&t, "Audio: on time, load %u %%; the slowest block took ", (unsigned)s->load_pct);
    if (ms10 >= 100u) {
        put(&t, "%lu ms (", (unsigned long)((ms10 + 5u) / 10u));
    } else {
        put(&t, "%lu.%lu ms (", (unsigned long)(ms10 / 10u), (unsigned long)(ms10 % 10u));
    }
    put_cause(&t, &s->worst);
    put(&t, ").");
    return buf;
}

static bool stall_slow(uint16_t blocks_per_s)
{
    return blocks_per_s != 0 && blocks_per_s < HUB_API_STALL_BEHIND_BLOCKS;
}

bool hub_api_stall_follow(hub_api_stall_follow_t *f, uint64_t now_ms, uint16_t blocks_per_s, uint32_t behind_s,
                          uint32_t late_blocks, uint32_t underruns)
{
    if (f->started && (behind_s > f->behind_s || late_blocks > f->late_blocks || underruns > f->underruns)) {
        f->grew = true;
        f->grew_ms = now_ms;
    }
    f->started = true;
    f->behind_s = behind_s;
    f->late_blocks = late_blocks;
    f->underruns = underruns;
    const bool slow = stall_slow(blocks_per_s);
    if (slow && !f->slow) {
        f->slow_ms = now_ms;
    }
    f->slow = slow;
    return slow && ((f->grew && now_ms - f->grew_ms < HUB_API_STALL_ALARM_MS) ||
                    now_ms - f->slow_ms >= HUB_API_STALL_ALARM_MS);
}

bool hub_api_stall_alarm(const hub_api_stall_t *s)
{
    return stall_slow(s->blocks_per_s) && (!s->followed || s->alarm);
}

const char *hub_api_sound_name(int sound)
{
    static const char *const names[] = {"off", "active", "shared", "asleep", "not_sent"};
    return sound >= 0 && sound < 5 ? names[sound] : "?";
}

const char *hub_api_load_text(const hub_api_load_t *l, char *buf, size_t len)
{
    text_t t = text_start(buf, len);
    put(&t, "Kit load %u %%: %u stream%s with sound, %u shared, %u asleep", (unsigned)l->cycle_pct,
        (unsigned)l->streams_with_sound, l->streams_with_sound == 1 ? "" : "s", (unsigned)l->shared,
        (unsigned)l->asleep);
    if (l->not_sent != 0) {
        put(&t, "; %u not sent", (unsigned)l->not_sent);
    }
    put(&t, "; %lu lost.", (unsigned long)l->lost);
    return buf;
}

bool hub_api_card_check(const show_profile_t *p, uint8_t card_channels, char *err, size_t len)
{
    return show_profile_check_card(p, card_channels, err, len);
}

/* ------------------------------------------------------------------------- */
/* Findings                                                                   */
/* ------------------------------------------------------------------------- */

static const char *const KIND_NAMES[HUB_API_FINDING_KINDS] = {
    [HUB_API_FINDING_NONE] = "",
    [HUB_API_FINDING_SILENT] = "SILENT",
    [HUB_API_FINDING_DUPLICATE] = "DUPLICATE",
    [HUB_API_FINDING_PAIR_UNMIXED] = "PAIR_UNMIXED",
    [HUB_API_FINDING_PAIR_SPLIT] = "PAIR_SPLIT",
    [HUB_API_FINDING_MIX_HALF_SILENT] = "MIX_HALF_SILENT",
    [HUB_API_FINDING_MIX_ANTIPHASE] = "MIX_ANTIPHASE",
    [HUB_API_FINDING_MIX_NOT_PAIR] = "MIX_NOT_PAIR",
};

const char *hub_api_finding_kind_name(unsigned kind)
{
    return kind < HUB_API_FINDING_KINDS ? KIND_NAMES[kind] : "?";
}

/* The kinds are router_check's own values, so a finding converts by copying its kind. */
_Static_assert(HUB_API_FINDING_SILENT == (int)ROUTER_CHECK_SILENT, "kind values");
_Static_assert(HUB_API_FINDING_DUPLICATE == (int)ROUTER_CHECK_DUPLICATE, "kind values");
_Static_assert(HUB_API_FINDING_PAIR_UNMIXED == (int)ROUTER_CHECK_PAIR_UNMIXED, "kind values");
_Static_assert(HUB_API_FINDING_PAIR_SPLIT == (int)ROUTER_CHECK_PAIR_SPLIT, "kind values");
_Static_assert(HUB_API_FINDING_MIX_HALF_SILENT == (int)ROUTER_CHECK_MIX_HALF_SILENT, "kind values");
_Static_assert(HUB_API_FINDING_MIX_ANTIPHASE == (int)ROUTER_CHECK_MIX_ANTIPHASE, "kind values");
_Static_assert(HUB_API_FINDING_MIX_NOT_PAIR == (int)ROUTER_CHECK_MIX_NOT_PAIR, "kind values");
_Static_assert(HUB_API_FINDING_KINDS == (int)ROUTER_CHECK_MIX_NOT_PAIR + 1, "a new router_check kind needs a name here");

void hub_api_findings_from_check(const show_profile_t *p, const router_check_finding_t *f, size_t n,
                                 hub_api_finding_t out[SHOW_MAX_BROADCASTS])
{
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        out[i] = (hub_api_finding_t){HUB_API_FINDING_NONE, -1, -1, -1, -1, -1, false};
    }
    for (size_t k = 0; k < n; k++) {
        const router_check_finding_t *r = &f[k];
        const int i = hub_api_broadcast_of_output(p, (int)r->bus * ROUTER_SIDES + (int)r->side);
        if (i < 0 || r->kind == 0 || (unsigned)r->kind >= HUB_API_FINDING_KINDS) {
            continue;
        }
        int other = -1;
        if (r->other_bus >= 0 && r->other_side >= 0) {
            other = hub_api_broadcast_of_output(p, r->other_bus * ROUTER_SIDES + r->other_side);
        }
        out[i] = (hub_api_finding_t){(uint8_t)r->kind, r->ch, r->ch2, (int8_t)other, r->sug_ch, r->sug_ch2, false};
    }
}

static bool finding_same(const hub_api_finding_t *a, const hub_api_finding_t *b)
{
    return a->kind == b->kind && a->ch == b->ch && a->ch2 == b->ch2 && a->other == b->other &&
           a->sug_ch == b->sug_ch && a->sug_ch2 == b->sug_ch2;
}

void hub_api_dismiss(hub_api_dismissals_t *d, int index, const hub_api_finding_t *f, hub_api_route_t route)
{
    if (index < 0 || index >= SHOW_MAX_BROADCASTS || f->kind == HUB_API_FINDING_NONE) {
        return;
    }
    d->on[index] = true;
    d->f[index] = *f;
    d->f[index].dismissed = false;
    d->route[index] = route;
}

void hub_api_apply_dismissals(hub_api_dismissals_t *d, hub_api_finding_t findings[SHOW_MAX_BROADCASTS],
                              const hub_api_route_t routes[SHOW_MAX_BROADCASTS])
{
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        findings[i].dismissed = false;
        if (!d->on[i]) {
            continue;
        }
        if (findings[i].kind == HUB_API_FINDING_NONE || !finding_same(&findings[i], &d->f[i]) ||
            !hub_api_route_same(routes[i], d->route[i])) {
            d->on[i] = false; /* the finding or the routing changed: show it again when it comes back */
            continue;
        }
        findings[i].dismissed = true;
    }
}

static const char *bname(const show_profile_t *p, int i)
{
    return (i >= 0 && i < SHOW_MAX_BROADCASTS) ? p->bcast[i].name : "?";
}

const char *hub_api_finding_text(const hub_api_finding_t *f, int index, const show_profile_t *p, char *buf,
                                 size_t len)
{
    text_t t = text_start(buf, len);
    const hub_api_route_t plays = {f->ch, f->ch2};
    const char *name = bname(p, index);
    switch (f->kind) {
        case HUB_API_FINDING_SILENT:
            put(&t, "%s plays ", name);
            put_channels(&t, plays);
            put(&t, ", which %s silent while other channels play.", f->ch2 < 0 ? "is" : "are");
            break;
        case HUB_API_FINDING_DUPLICATE:
            put(&t, "%s carries the same audio as %s (", name, bname(p, f->other));
            put_channels(&t, plays);
            put(&t, ").");
            break;
        case HUB_API_FINDING_PAIR_UNMIXED: {
            put(&t, "%s plays ", name);
            put_channels(&t, plays);
            put(&t, ", one half of the stereo pair ");
            put_channels(&t, (hub_api_route_t){f->sug_ch, f->sug_ch2});
            put(&t, ".");
            break;
        }
        case HUB_API_FINDING_PAIR_SPLIT:
            put(&t, "%s and %s play the two halves of one stereo pair.", name, bname(p, f->other));
            break;
        case HUB_API_FINDING_MIX_HALF_SILENT:
            put(&t, "%s mixes ", name);
            put_channels(&t, plays);
            put(&t, ", but USB %d is silent: 6 dB too quiet.", (f->sug_ch == f->ch ? f->ch2 : f->ch) + 1);
            break;
        case HUB_API_FINDING_MIX_ANTIPHASE:
            put(&t, "%s mixes ", name);
            put_channels(&t, plays);
            put(&t, " in anti-phase: the mix cancels.");
            break;
        case HUB_API_FINDING_MIX_NOT_PAIR:
            put(&t, "%s mixes ", name);
            put_channels(&t, plays);
            put(&t, ", which do not sound like one stereo pair (two versions?).");
            break;
        default:
            return buf;
    }
    if (f->sug_ch >= 0) {
        put(&t, " Suggested: ");
        put_route(&t, (hub_api_route_t){f->sug_ch, f->sug_ch2});
        put(&t, ".");
    } else {
        put(&t, " Choose a source.");
    }
    return buf;
}

/* ------------------------------------------------------------------------- */
/* Requests, who asks, the journal                                            */
/* ------------------------------------------------------------------------- */

static const char *const CMD_NAMES[HUB_API_CMDS] = {
    [HUB_API_CMD_START] = "start",
    [HUB_API_CMD_STOP] = "stop",
    [HUB_API_CMD_SHOW_MODE] = "show_mode",
    [HUB_API_CMD_ROUTING_TEST] = "routing_test",
    [HUB_API_CMD_MONITOR] = "monitor",
    [HUB_API_CMD_MONITOR_VOLUME] = "monitor_volume",
    [HUB_API_CMD_ROUTE] = "route",
    [HUB_API_CMD_ROUTE_RESET] = "route_reset",
    [HUB_API_CMD_SUGGESTION_APPLY] = "suggestion_apply",
    [HUB_API_CMD_SUGGESTION_DISMISS] = "suggestion_dismiss",
    [HUB_API_CMD_RELOAD_PROFILE] = "reload_profile",
    [HUB_API_CMD_PROFILE_APPLY] = "profile_apply",
    [HUB_API_CMD_PROFILE_SAVE] = "profile_save",
    [HUB_API_CMD_PROFILE_DELETE] = "profile_delete",
    [HUB_API_CMD_NOW_PLAYING] = "now_playing",
    [HUB_API_CMD_CAPTION_UPLOAD] = "caption_upload",
    [HUB_API_CMD_CAPTION_DELETE] = "caption_delete",
    [HUB_API_CMD_CAPTION_LIVE] = "caption_live",
    [HUB_API_CMD_AURACAST_LATENCY] = "auracast_latency",
    [HUB_API_CMD_CHAN_MAP] = "chan_map",
    [HUB_API_CMD_HUB_ADDRESS] = "hub_address",
    [HUB_API_CMD_RESTART] = "restart",
    [HUB_API_CMD_PENDING_ANSWER] = "pending_answer",
};

_Static_assert(HUB_API_CMDS == (int)HUB_API_CMD_PENDING_ANSWER + 1, "a new action needs a name here");

const char *hub_api_cmd_name(hub_api_cmd_t c)
{
    return (unsigned)c < HUB_API_CMDS ? CMD_NAMES[c] : "?";
}

bool hub_api_cmd_parse(const char *name, hub_api_cmd_t *out)
{
    for (unsigned c = 0; name != NULL && c < HUB_API_CMDS; c++) {
        if (strcmp(name, CMD_NAMES[c]) == 0) {
            *out = (hub_api_cmd_t)c;
            return true;
        }
    }
    return false;
}

const char *hub_api_origin_name(hub_api_origin_t o)
{
    switch (o) {
        case HUB_API_FROM_TOUCH:
            return "touch";
        case HUB_API_FROM_CABLE:
            return "cable";
        case HUB_API_FROM_LAN:
            return "lan";
    }
    return "?";
}

#define WORD_MAX 40     /* bytes of a client, an address or a file name in the journal */
#define HUB_WORD_MAX 15 /* bytes of a refused hub_address field in the journal ("255.255.255.255") */

/* A word from outside: at most max (<= WORD_MAX) bytes, one journal word. */
static void put_word_n(text_t *t, const char *s, size_t max)
{
    char w[WORD_MAX + 1];
    size_t n = 0;
    for (; s != NULL && s[n] != '\0' && n < max && n < WORD_MAX; n++) {
        const unsigned char c = (unsigned char)s[n];
        w[n] = (c <= ' ' || c == 0x7f) ? '_' : (char)c;
    }
    w[n] = '\0';
    put(t, "%s", w);
}

/* A word from outside (client name, address, file name): at most WORD_MAX bytes, one journal word. */
static void put_word(text_t *t, const char *s)
{
    put_word_n(t, s, WORD_MAX);
}

static void put_who(text_t *t, const hub_api_who_t *who)
{
    put(t, "%s", hub_api_origin_name(who->from));
    if (who->from == HUB_API_FROM_LAN && who->addr != NULL && who->addr[0] != '\0') {
        put(t, " ");
        put_word(t, who->addr);
    }
    if (who->client != NULL && who->client[0] != '\0') {
        put(t, " ");
        put_word(t, who->client);
    }
}

const char *hub_api_who_text(const hub_api_who_t *who, char *buf, size_t len)
{
    text_t t = text_start(buf, len);
    put_who(&t, who);
    return buf;
}

const char *hub_api_journal_text(const hub_api_who_t *who, const hub_api_req_t *rq, const char *result, char *buf,
                                 size_t len)
{
    text_t t = text_start(buf, len);
    put_who(&t, who);
    put(&t, " %s", hub_api_cmd_name(rq->cmd));
    bool takes_confirm = true;
    switch (rq->cmd) {
        case HUB_API_CMD_START:
            takes_confirm = false;
            break;
        case HUB_API_CMD_STOP:
        case HUB_API_CMD_RELOAD_PROFILE:
            break;
        case HUB_API_CMD_SHOW_MODE:
        case HUB_API_CMD_ROUTING_TEST:
            put(&t, " on=%d", rq->on ? 1 : 0);
            break;
        case HUB_API_CMD_MONITOR:
            if (rq->by_broadcast) {
                put(&t, " broadcast=%d", rq->broadcast < 0 ? -1 : rq->broadcast + 1);
            } else {
                put(&t, " channel=%d", rq->ch);
            }
            takes_confirm = false;
            break;
        case HUB_API_CMD_MONITOR_VOLUME:
            put(&t, " volume=%d", rq->volume);
            takes_confirm = false;
            break;
        case HUB_API_CMD_ROUTE:
            put(&t, " broadcast=%d ch=%d ch2=%d", rq->broadcast + 1, rq->ch, rq->ch2);
            break;
        case HUB_API_CMD_ROUTE_RESET:
            if (rq->broadcast < 0) {
                put(&t, " broadcast=all");
            } else {
                put(&t, " broadcast=%d", rq->broadcast + 1);
            }
            break;
        case HUB_API_CMD_SUGGESTION_APPLY:
            put(&t, " broadcast=%d", rq->broadcast + 1);
            break;
        case HUB_API_CMD_SUGGESTION_DISMISS:
            put(&t, " broadcast=%d", rq->broadcast + 1);
            takes_confirm = false;
            break;
        case HUB_API_CMD_PROFILE_APPLY:
        case HUB_API_CMD_PROFILE_SAVE:
        case HUB_API_CMD_PROFILE_DELETE:
            put(&t, " name=");
            put_word(&t, rq->name);
            if (rq->cmd == HUB_API_CMD_PROFILE_SAVE) {
                put(&t, " bytes=%lu", (unsigned long)rq->text_len);
            }
            takes_confirm = rq->cmd == HUB_API_CMD_PROFILE_APPLY;
            break;
        case HUB_API_CMD_NOW_PLAYING: /* hub_ctl journals its as-run lines instead (hub_api_np_report()) */
            if (rq->np != NULL) {
                put(&t, " state=%s", hub_api_np_state_name(rq->np->state));
            }
            takes_confirm = false;
            break;
        case HUB_API_CMD_CAPTION_UPLOAD: /* hub_ctl journals the start and the end of an upload, not each chunk */
        case HUB_API_CMD_CAPTION_DELETE:
        case HUB_API_CMD_CAPTION_LIVE: /* never the text */
            if (rq->cc != NULL) {
                if (rq->cc->session == 0) {
                    put(&t, " session=all");
                } else {
                    put(&t, " session=%u", (unsigned)rq->cc->session);
                }
                if (rq->cmd == HUB_API_CMD_CAPTION_UPLOAD) {
                    put(&t, " size=%lu", (unsigned long)rq->cc->size);
                }
            }
            takes_confirm = false;
            break;
        case HUB_API_CMD_AURACAST_LATENCY:
            put(&t, " us=%lu", (unsigned long)rq->us);
            break;
        case HUB_API_CMD_CHAN_MAP: { /* a valid list as kit.ini writes it ("1,6"), else as sent: one word */
            uint16_t avoid = 0;
            char list[40];
            put(&t, " avoid_wifi=");
            if (hub_api_wifi_parse(rq->list, &avoid, NULL, 0) == HUB_API_OK) {
                put(&t, "%s", hub_api_wifi_list_text(avoid, list, sizeof list));
            } else {
                put_word(&t, rq->list);
            }
            takes_confirm = false;
            break;
        }
        case HUB_API_CMD_HUB_ADDRESS: { /* the values as taken, else the fields as sent (one short word each) */
            hub_api_hub_addr_t a;
            const bool ok = hub_api_hub_addr_parse(rq, &a, NULL) == HUB_API_OK;
            if (ok && a.ip == 0) {
                put(&t, " clear=1");
            } else if (ok) {
                char ip[16], mask[16], gw[16];
                put(&t, " address=%s netmask=%s gateway=%s dhcp=%s", hub_api_ipv4_text(a.ip, ip, sizeof ip),
                    hub_api_ipv4_text(a.netmask, mask, sizeof mask), hub_api_ipv4_text(a.gw, gw, sizeof gw),
                    hub_api_hub_dhcp_name(a.dhcp));
                if (a.dhcp == HUB_API_HUB_DHCP_FIRST) {
                    put(&t, " dhcp_wait=%u", (unsigned)a.dhcp_wait_s);
                }
            } else {
                const char *const sent[] = {rq->clear, rq->address, rq->netmask, rq->gateway, rq->dhcp, rq->dhcp_wait};
                const char *const name[] = {"clear", "address", "netmask", "gateway", "dhcp", "dhcp_wait"};
                for (size_t i = 0; i < sizeof sent / sizeof sent[0]; i++) {
                    if (sent[i] != NULL) {
                        put(&t, " %s=", name[i]);
                        put_word_n(&t, sent[i], HUB_WORD_MAX);
                    }
                }
            }
            takes_confirm = false;
            break;
        }
        case HUB_API_CMD_RESTART:
            break;
        case HUB_API_CMD_PENDING_ANSWER: /* confirm=0 says something here: it declines */
            put(&t, " id=%lu confirm=%d", (unsigned long)rq->pending_id, rq->confirmed ? 1 : 0);
            takes_confirm = false;
            break;
    }
    if (takes_confirm && rq->confirmed) {
        put(&t, " confirm=1");
    }
    put(&t, " -> %s", result != NULL ? result : "?");
    return buf;
}

const char *hub_api_reset_confirm_text(const show_profile_t *p, unsigned mask, char *buf, size_t len)
{
    text_t t = text_start(buf, len);
    if (put_names(&t, p, mask) == 0) {
        put(&t, "-");
    }
    put(&t, ": back to the profile's routes.");
    return buf;
}

/* ------------------------------------------------------------------------- */
/* The PIN                                                                    */
/* ------------------------------------------------------------------------- */

#define PIN_CMP_MAX 32 /* bytes compared; a longer given PIN is wrong */

static size_t bounded_len(const char *s, size_t max)
{
    size_t n = 0;
    while (n < max && s[n] != '\0') {
        n++;
    }
    return n;
}

bool hub_api_pin_valid(const char *pin)
{
    if (pin == NULL) {
        return false;
    }
    size_t n = 0;
    for (; pin[n] != '\0'; n++) {
        if (pin[n] < '0' || pin[n] > '9' || n >= HUB_API_PIN_MAX) {
            return false;
        }
    }
    return n >= HUB_API_PIN_MIN;
}

bool hub_api_pin_equal(const char *a, const char *b)
{
    a = a != NULL ? a : "";
    b = b != NULL ? b : "";
    const size_t la = bounded_len(a, PIN_CMP_MAX + 1), lb = bounded_len(b, PIN_CMP_MAX + 1);
    unsigned diff = (unsigned)(la ^ lb) | (lb > PIN_CMP_MAX ? 1u : 0u);
    for (size_t i = 0; i < PIN_CMP_MAX; i++) { /* every byte, wherever the first difference is */
        const unsigned x = i < la ? (unsigned char)a[i] : 0u, y = i < lb ? (unsigned char)b[i] : 0u;
        diff |= x ^ y;
    }
    return diff == 0;
}

hub_api_err_t hub_api_pin_check(hub_api_pin_guard_t *g, const char *expected, const char *given, uint64_t now_ms,
                                hub_api_pin_result_t *r)
{
    hub_api_pin_result_t scratch;
    if (r == NULL) {
        r = &scratch;
    }
    memset(r, 0, sizeof *r);
    if (expected == NULL || expected[0] == '\0') {
        return HUB_API_ERR_PIN_NOT_SET;
    }
    if (now_ms < g->locked_until) {
        r->retry_after_ms = (uint32_t)(g->locked_until - now_ms);
        return HUB_API_ERR_LOCKED_OUT;
    }
    if (given == NULL || given[0] == '\0') {
        return HUB_API_ERR_PIN_REQUIRED;
    }
    if (hub_api_pin_equal(expected, given)) {
        g->fails = 0;
        g->lock_ms = 0;
        return HUB_API_OK;
    }
    if (g->fails < UINT32_MAX) {
        g->fails++;
    }
    r->counted = true;
    if (g->fails >= HUB_API_PIN_TRIES) {
        if (g->lock_ms == 0) {
            g->lock_ms = HUB_API_PIN_LOCK_MS;
        } else {
            g->lock_ms = g->lock_ms >= HUB_API_PIN_LOCK_MAX / 2 ? HUB_API_PIN_LOCK_MAX : g->lock_ms * 2;
        }
        g->locked_until = now_ms + g->lock_ms;
        r->retry_after_ms = g->lock_ms;
        r->locked_now = true;
        return HUB_API_ERR_LOCKED_OUT;
    }
    r->attempts_left = (int)(HUB_API_PIN_TRIES - g->fails);
    return HUB_API_ERR_PIN_WRONG;
}

hub_api_err_t hub_api_lan_pin_check(bool lan_open, hub_api_pin_guard_t *g, const char *expected, const char *given,
                                    uint64_t now_ms, hub_api_pin_result_t *r)
{
    if (!lan_open) {
        return hub_api_pin_check(g, expected, given, now_ms, r);
    }
    if (r != NULL) {
        memset(r, 0, sizeof *r);
    }
    return HUB_API_OK; /* ADR-0013: no PIN asked, nothing counted, the lockout untouched */
}

/* ------------------------------------------------------------------------- */
/* The venue details                                                          */
/* ------------------------------------------------------------------------- */

const char *hub_api_venue_key(int field)
{
    static const char *const k[HUB_API_VENUE_FIELDS] = {"wifi_name", "name", "url"};
    return field >= 0 && field < HUB_API_VENUE_FIELDS ? k[field] : "?";
}

const char *hub_api_venue_source_name(int src)
{
    static const char *const k[] = {"default", "control.ini", "invalid"};
    return src >= 0 && src < (int)(sizeof k / sizeof k[0]) ? k[src] : "?";
}

/* ------------------------------------------------------------------------- */
/* Phones listening: direct copies to each phone                              */
/* ------------------------------------------------------------------------- */

const char *hub_api_direct_key(int key)
{
    static const char *const k[HUB_API_DIRECT_KEYS] = {"on", "max_copies", "frames"};
    return key >= 0 && key < HUB_API_DIRECT_KEYS ? k[key] : "?";
}

void hub_api_direct_resolve(bool file_on, unsigned file_max_copies, unsigned file_frames,
                            const int src[HUB_API_DIRECT_KEYS], const int line[HUB_API_DIRECT_KEYS], bool build_on,
                            unsigned build_cap, unsigned build_frames, hub_api_direct_setting_t *out)
{
    enum { SRC_DEFAULT = 0, SRC_SET = 1, SRC_INVALID = 2 };
    memset(out, 0, sizeof *out);
    for (int k = 0; k < HUB_API_DIRECT_KEYS; k++) {
        const int s = src != NULL ? src[k] : SRC_DEFAULT;
        out->src[k] = (uint8_t)(s == SRC_DEFAULT || s == SRC_SET ? s : SRC_INVALID);
        out->line[k] = line != NULL && out->src[k] != SRC_DEFAULT && line[k] > 0 ? line[k] : 0;
    }
    /* A value that is set but cannot be one (0 copies, 0 frames) is the build's too: never 0 in info. */
    out->on = out->src[0] == SRC_SET ? file_on : build_on;
    out->max_copies = (uint16_t)(out->src[1] == SRC_SET && file_max_copies != 0 ? file_max_copies : build_cap);
    out->frames = (uint8_t)(out->src[2] == SRC_SET && file_frames != 0 ? file_frames : build_frames);
}

bool hub_api_direct_full(bool on, unsigned copies, unsigned cap)
{
    return on && cap != 0 && copies >= cap;
}

const char *hub_api_direct_text(const hub_api_direct_t *d, char *buf, size_t len)
{
    if (!d->on) {
        snprintf(buf, len, "Phone copies are off.");
    } else if (hub_api_direct_full(true, d->copies, d->cap)) {
        snprintf(buf, len, "Phones listening: %u of %u: full; more phones play the shared stream.", (unsigned)d->copies,
                 (unsigned)d->cap);
    } else {
        snprintf(buf, len, "Phones listening: %u (most %u, room for %u).", (unsigned)d->copies, (unsigned)d->peak,
                 (unsigned)d->cap);
    }
    return buf;
}
