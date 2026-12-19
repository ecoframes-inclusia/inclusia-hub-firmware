/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_ctl's stereo capacity, each stream's channels and each version's role (control-api.md "Stereo, the hub's id and
 * the line out", "Each version's role and the film's original language"; ADR-0036 S2): what hub_ctl_get_stereo() and
 * hub_ctl_get_roles() answer, from net_mcast's stats and the live profile. Apart from hub_ctl.c so the host tests check
 * it (test/test_hub_ctl_stereo.c). No lock, no state. Added 2026-11-02 (p4-ctl/stereo-roles).
 */
#pragma once

#include "hub_api.h"
#include "net_mcast.h"
#include "show_profile.h"

/**
 * info.stereo.phone_streams from the encoder card's numbers: the hub's limit, not the room left in the plan on the hub
 * (control-api.md "The hub's stereo capacity"). room_x10 0 (an encoder with a fixed stereo_max, or no room known): cap_now,
 * net_mcast's stereo_cap. room_x10 above 0: the most stereo streams any plan can have (enc_link_stereo_fit(), the best
 * over any number of streams: 8 at K 1.8 and room 9.0, also while cap_now is 0 with 16 mono streams on).
 */
unsigned hub_ctl_stereo_limit(unsigned cap_now, unsigned room_x10, unsigned cost_x10);

/**
 * hub_ctl_get_stereo(): the capacity and each stream's channels from net_mcast's stats (1 for a stream not sent or sent
 * mono, 2 for stereo packets), on a build without the stereo code hub_api_stereo_mono(). Auracast stays mono until
 * ADR-0036 S3: cap.broadcasts 0 and air_stereo false, whatever the profile's auracast_layout says.
 */
void hub_ctl_stereo_of(const net_mcast_stats_t *st, hub_api_stereo_t *out);

/** hub_ctl_get_roles(): the roles of the profile's versions by hub stream (broadcast N = stream N, [phone.N] = stream
 *  4 + N) and its original_lang. A role outside the list reads unknown (show_profile_validate() refuses one). */
void hub_ctl_roles_of(const show_profile_t *p, hub_api_roles_t *out);

/** status.change_count's signature, net_mcast's part (added 2026-11-03, ADR-0041): running, the link, the streams sent,
 *  paused, failed, from the laptop, quiet, from the card and ended, stereo, each source and health, the bitrate, the
 *  encoder's state. The rest of `in` is left as it is. */
void hub_ctl_change_in_of(const net_mcast_stats_t *st, hub_api_change_in_t *in);

/**
 * Each stream's source and health for status (hub_ctl_get_plan(), 16 entries), true to what is sent (added 2026-11-03;
 * measurements/hub-audio-2026-11-02.md step 4). source_all comes from the laptop layer's roles, and after the encoder card
 * goes net_mcast overwrites only the card's and the ended streams, so a stream the hub took back can read `off` while it
 * sends. sent_all is what is sent: a stream sent with source off (not one the card's going ended) is the hub's own; one
 * the hub is said to encode but that is not sent (shed by the governor) is off, as np_laptop_source_t says. Sources
 * laptop, none and encoder stay as reported.
 */
void hub_ctl_sources_of(const net_mcast_stats_t *st, hub_api_stream_src_t *all);
