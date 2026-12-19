/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "router_profile.h"

#include <string.h>

_Static_assert(ROUTER_PHONE_FEEDS == SHOW_MAX_PHONE_STREAMS, "one phone feed per phone-only stream");

/* hub16 (2026-10-07): the phone-only streams the profile holds, [phone.1..12] once contract/show-profile-plan
 * (SHOW_MAX_PHONE_STREAMS_ALL) is merged, [phone.1..4] before; phone feed i = [phone.<i+1>] either way. */
#ifdef SHOW_MAX_PHONE_STREAMS_ALL
#define PROFILE_PHONES SHOW_MAX_PHONE_STREAMS_ALL
_Static_assert(ROUTER_PHONE_FEEDS_ALL == SHOW_MAX_PHONE_STREAMS_ALL, "one phone feed per phone-only stream");
#else
#define PROFILE_PHONES SHOW_MAX_PHONE_STREAMS
#endif

/* stereo (2026-10-29, ADR-0036): show_profile's `stereo = 1` (contract/profile-stereo: SHOW_HAS_STEREO, `bool stereo` at
 * the end of show_broadcast_t and show_phone_stream_t; the file writes the pair as usb_channel = L, mix_with = L + 1).
 * Before that contract is on main every version reads mono, so the maps are exactly the ones before. */
#ifdef SHOW_HAS_STEREO
#define VERSION_STEREO(v) ((v)->stereo)
#else
#define VERSION_STEREO(v) false
#endif

/* A stereo version must be the mix of a pair that starts on an odd USB channel (router_stereo_pair_check()). */
static bool stereo_ok(bool stereo, bool mix, uint8_t usb_channel, uint8_t mix_with, uint8_t in_channels)
{
    return !stereo || (mix && router_stereo_pair_check(usb_channel, mix_with, in_channels, NULL, 0));
}

static bool channel_ok(unsigned ch, uint8_t in_channels)
{
    return ch < in_channels && ch < ROUTER_MAX_IN_CH_ALL;
}

/* The one placement rule of the functions below: an enabled broadcast on an existing output, reading
 * only channels the card has (both of a mix, two different ones). Sets *bus on success. s31tdm (2026-10-24): an
 * output is a slot below `slots` (ROUTER_SIDES, or ROUTER_TDM_SLOTS with 4-slot buses). */
static bool placeable(const show_broadcast_t *bc, uint8_t in_channels, unsigned slots, int *bus)
{
    *bus = bc->board - 'A';
    if (!bc->enabled || *bus < 0 || *bus >= ROUTER_BUSES || bc->slot >= slots ||
        !channel_ok(bc->usb_channel, in_channels)) {
        return false;
    }
    if (!stereo_ok(VERSION_STEREO(bc), bc->mix, bc->usb_channel, bc->mix_with, in_channels)) {
        return false;
    }
    return !bc->mix || (channel_ok(bc->mix_with, in_channels) && bc->mix_with != bc->usb_channel);
}

/* The same rule for a phone-only stream: enabled, reading only channels the card has. */
static bool phone_placeable(const show_phone_stream_t *ph, uint8_t in_channels)
{
    if (!ph->enabled || !channel_ok(ph->usb_channel, in_channels)) {
        return false;
    }
    if (!stereo_ok(VERSION_STEREO(ph), ph->mix, ph->usb_channel, ph->mix_with, in_channels)) {
        return false;
    }
    return !ph->mix || (channel_ok(ph->mix_with, in_channels) && ph->mix_with != ph->usb_channel);
}

static bool map_from_profile(const show_profile_t *p, uint8_t in_channels, unsigned slots, router_map_t *out)
{
    memset(out, 0, sizeof *out);
    for (int bus = 0; bus < ROUTER_BUSES; bus++) {
        for (int side = 0; side < ROUTER_SIDES; side++) {
            out->src[bus][side] = ROUTER_SILENCE;
        }
    }
    bool used[ROUTER_BUSES][ROUTER_TDM_SLOTS] = {{false}};
    bool ok = true;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *bc = &p->bcast[i];
        int bus;
        if (!bc->enabled) {
            continue;
        }
        if (!placeable(bc, in_channels, slots, &bus)) {
            ok = false;
            continue;
        }
        if (used[bus][bc->slot]) {
            ok = false;
        }
        used[bus][bc->slot] = true;
        const int8_t src2 = bc->mix ? (int8_t)bc->mix_with : (int8_t)0;
        if (bc->slot < ROUTER_SIDES) {
            out->src[bus][bc->slot] = (int8_t)bc->usb_channel;
            out->mix[bus][bc->slot] = bc->mix;
            out->src2[bus][bc->slot] = src2;
            out->stereo[bus][bc->slot] = VERSION_STEREO(bc);
        } else { /* s31tdm: slots 2-3 of a 4-slot bus */
            const int j = bc->slot - ROUTER_SIDES;
            out->hi_on[bus][j] = true;
            out->hi_src[bus][j] = (int8_t)bc->usb_channel;
            out->hi_mix[bus][j] = bc->mix;
            out->hi_src2[bus][j] = src2;
            out->hi_stereo[bus][j] = VERSION_STEREO(bc);
        }
    }
    for (int i = 0; i < PROFILE_PHONES; i++) { /* phone-feeds: phone feed i = [phone.<i+1>] */
        const show_phone_stream_t *ph = &p->phone[i];
        if (!ph->enabled) {
            continue;
        }
        if (!phone_placeable(ph, in_channels)) {
            ok = false;
            continue;
        }
        out->phone_on[i] = true;
        out->phone_src[i] = (int8_t)ph->usb_channel;
        out->phone_mix[i] = ph->mix;
        out->phone_src2[i] = ph->mix ? (int8_t)ph->mix_with : (int8_t)0;
        out->phone_stereo[i] = VERSION_STEREO(ph);
    }
    return ok;
}

static int broadcast_at(const show_profile_t *p, uint8_t in_channels, unsigned slots, unsigned bus, unsigned side)
{
    /* Newest first: in map_from_profile() the last broadcast placed on an output wins. */
    for (int i = SHOW_MAX_BROADCASTS - 1; i >= 0; i--) {
        const show_broadcast_t *bc = &p->bcast[i];
        int b;
        if (placeable(bc, in_channels, slots, &b) && (unsigned)b == bus && bc->slot == side) {
            return i;
        }
    }
    return -1;
}

/* s31tdm: ROUTER_SIDES for anything but ROUTER_TDM_SLOTS, as router_init() resolves router_cfg_t.bus_slots. */
static unsigned slots_of(uint8_t bus_slots)
{
    return bus_slots == ROUTER_TDM_SLOTS ? ROUTER_TDM_SLOTS : ROUTER_SIDES;
}

bool router_map_from_profile(const show_profile_t *p, uint8_t in_channels, router_map_t *out)
{
    return map_from_profile(p, in_channels, ROUTER_SIDES, out);
}

int router_profile_broadcast_at(const show_profile_t *p, uint8_t in_channels, unsigned bus, unsigned side)
{
    return broadcast_at(p, in_channels, ROUTER_SIDES, bus, side);
}

bool router_map_from_profile_slots(const show_profile_t *p, uint8_t in_channels, uint8_t bus_slots, router_map_t *out)
{
    return map_from_profile(p, in_channels, slots_of(bus_slots), out);
}

int router_profile_broadcast_at_slot(const show_profile_t *p, uint8_t in_channels, uint8_t bus_slots, unsigned bus,
                                     unsigned slot)
{
    return broadcast_at(p, in_channels, slots_of(bus_slots), bus, slot);
}
