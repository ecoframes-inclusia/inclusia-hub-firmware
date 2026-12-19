/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * router_profile — the router map of a show profile (docs/show-profile.md).
 *
 * Part of the router component (contract "audio-hub-taps-and-channel-order"); kept
 * out of router.h so that router users do not need show_profile. Added 2026-09-26 (router-mix);
 * router_profile_broadcast_at() added 2026-09-26 (router-check); the profile's mixes (mix/mix_with,
 * contract show-profile-format, ADR-0009) mapped since 2026-09-27; the phone-only streams ([phone.1..4],
 * ADR-0019) mapped to the phone feeds since 2026-10-05 (phone-feeds); [phone.5..12] (show-profile-plan,
 * SHOW_MAX_PHONE_STREAMS_ALL) to phone feeds 4..11 since 2026-10-07 (hub16), once show_profile.h has them.
 * Added 2026-10-24 (s31tdm, 4-slot TDM buses): router_map_from_profile_slots() and router_profile_broadcast_at_slot();
 * router_map_from_profile() and router_profile_broadcast_at() are unchanged (slots 0 and 1).
 * Added 2026-10-29 (stereo, ADR-0036): the profile's `stereo = 1` ([broadcast.N] / [phone.N], contract show-profile-
 * format's contract/profile-stereo, read once show_profile.h defines SHOW_HAS_STEREO): every map function below sets
 * the feed's stereo flag (map.stereo / hi_stereo / phone_stereo) for a stereo version, whose usb_channel / mix_with
 * the profile writes as the pair (L, L + 1), so the feed itself is the mix it was (rule 3) and its pair is kept for
 * router_process_pairs(). A stereo version that is not the mix of a pair starting on an odd USB channel
 * (router_stereo_pair_check(); show_profile_validate() refuses it first) is left out as any misplaced one (false,
 * silent), never played as half a pair or as mono. Under ADR-0036 layout A (the default, the only one the router maps)
 * a stereo broadcast is one bus slot playing the mix; layout S's three slots (left, right, mono copy) are mapped in
 * phase S3. Without SHOW_HAS_STEREO, or for a profile without the key, every map is the one before.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "router.h"
#include "show_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Router map of a profile: board A -> bus 0, board B -> bus 1, slot 0/1 -> L/R (docs/hardware/wiring.md);
 * each enabled broadcast is fed by its USB channel; outputs without an enabled broadcast are silent;
 * no overrides (the routing test adds its own).
 *
 * Mixes: a broadcast with mix set plays the mono mix (usb_channel + mix_with) / 2 (-6 dB):
 * map.mix = true, map.src = usb_channel, map.src2 = mix_with. Without mix, map.mix = false and
 * map.src2 = 0 (mix_with is ignored).
 *
 * Phone-only streams (phone-feeds, 2026-10-05): each enabled p->phone[i] feeds phone feed i
 * (map.phone_on[i] = true, phone_src = usb_channel, phone_mix / phone_src2 as a broadcast's mix); a disabled
 * one leaves phone_on[i] false (silent, nothing rendered for the phones). A profile without [phone.N]
 * sections gives the map it gave before. hub16 (2026-10-07): all of the profile's phone streams, up to
 * ROUTER_PHONE_FEEDS_ALL ([phone.1..12] with show-profile-plan's SHOW_MAX_PHONE_STREAMS_ALL); a router configured
 * for fewer phone feeds (router_cfg_t.phone_feeds, 4 in the 8-channel hub) ignores the ones above its count.
 *
 * @param in_channels the USB channel count (usb_audio_channels()), 2..ROUTER_MAX_IN_CH_ALL (16 since hub16; 8 before)
 * @return false if an enabled broadcast could not be placed: a board or slot out of range, a USB channel
 *         >= in_channels (usb_channel, or mix_with of a mix), a mix of a channel with itself, or two
 *         broadcasts on one output (the last one wins); or an enabled phone stream reads a channel the card
 *         lacks or mixes a channel with itself. A validated profile (show_profile_validate() with
 *         input_channels = in_channels) never returns false. The map is filled either way, with the
 *         misplaced broadcasts and phone streams left out (silent: never one half of a mix alone), and
 *         always passes router_map_valid().
 */
bool router_map_from_profile(const show_profile_t *p, uint8_t in_channels, router_map_t *out);

/**
 * The broadcast (index into p->bcast, profile order) that router_map_from_profile() places on output
 * (bus, side), or -1 if none (also for a broadcast it left out): e.g. to name the broadcast of a
 * router_check finding. Added by router-check (2026-09-26).
 */
int router_profile_broadcast_at(const show_profile_t *p, uint8_t in_channels, unsigned bus, unsigned side);

/**
 * s31tdm (2026-10-24; our layout Option A: each S31 sends 4 languages, 2 BIGs x 2 BIS, so a bus carries 4
 * slots): router_map_from_profile() for a router with bus_slots slots a bus (router_cfg_t.bus_slots; use
 * audio_hub_bus_slots()). ROUTER_TDM_SLOTS: board A/B slot 0..3 -> bus 0/1 slot 0..3, slots 0 and 1 as
 * router_map_from_profile() places them, slots 2 and 3 on map.hi_on/hi_src/hi_mix/hi_src2[bus][slot - 2] with the
 * same rules (a mix, a channel the card lacks, two broadcasts on one slot); any other bus_slots: exactly
 * router_map_from_profile(). A profile with only slots 0 and 1 (every profile show_profile validates today) gives the
 * same map either way, hi_* all off.
 */
bool router_map_from_profile_slots(const show_profile_t *p, uint8_t in_channels, uint8_t bus_slots, router_map_t *out);

/** router_profile_broadcast_at() for router_map_from_profile_slots(): the broadcast on bus slot (bus, slot), -1 if
 *  none. */
int router_profile_broadcast_at_slot(const show_profile_t *p, uint8_t in_channels, uint8_t bus_slots, unsigned bus,
                                     unsigned slot);

#ifdef __cplusplus
}
#endif
