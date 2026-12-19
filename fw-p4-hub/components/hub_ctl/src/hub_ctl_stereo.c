/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* hub_ctl's stereo capacity, channels and roles (hub_ctl_stereo.h). Pure C. */
#include "hub_ctl_stereo.h"

#include <string.h>

#include "enc_link.h"

_Static_assert(HUB_API_STREAMS_ALL == SHOW_MAX_BROADCASTS + SHOW_MAX_PHONE_STREAMS_ALL, "hub streams 1..16");
_Static_assert(HUB_API_STREAMS_ALL == NET_MCAST_STREAMS_ALL, "channels_all is hub_api_stereo_t.channels");

#ifdef NET_MCAST_STEREO_ROOM
/* net_mcast_mono_reason_t's numbers are hub_api_mono_reason_t's (docs/multicast.md "The encoder's room") */
_Static_assert((int)NET_MCAST_MONO_NONE == (int)HUB_API_MONO_NONE, "mono reasons");
_Static_assert((int)NET_MCAST_MONO_HUB_ENCODER == (int)HUB_API_MONO_HUB_ENCODER, "mono reasons");
_Static_assert((int)NET_MCAST_MONO_LAPTOP == (int)HUB_API_MONO_LAPTOP, "mono reasons");
_Static_assert((int)NET_MCAST_MONO_CARD_NO_STEREO == (int)HUB_API_MONO_CARD_NO_STEREO, "mono reasons");
_Static_assert((int)NET_MCAST_MONO_CARD_FULL == (int)HUB_API_MONO_CARD_FULL, "mono reasons");
_Static_assert((int)NET_MCAST_MONO_NO_LINK_CHANNEL == (int)HUB_API_MONO_NO_LINK_CHANNEL, "mono reasons");
_Static_assert((int)NET_MCAST_MONO_NO_PAIR == (int)HUB_API_MONO_NO_PAIR, "mono reasons");
#endif

#ifdef SHOW_HAS_ROLE
/* show_role_t's numbers are hub_api_role_t's (docs/show-profile.md "Roles and the original language") */
_Static_assert((int)SHOW_ROLE_UNKNOWN == (int)HUB_API_ROLE_UNKNOWN, "role numbers");
_Static_assert((int)SHOW_ROLE_ORIGINAL == (int)HUB_API_ROLE_ORIGINAL, "role numbers");
_Static_assert((int)SHOW_ROLE_DUB == (int)HUB_API_ROLE_DUB, "role numbers");
_Static_assert((int)SHOW_ROLE_AD == (int)HUB_API_ROLE_AD, "role numbers");
_Static_assert((int)SHOW_ROLE_HOH == (int)HUB_API_ROLE_HOH, "role numbers");
_Static_assert((int)SHOW_ROLE_KIDS == (int)HUB_API_ROLE_KIDS, "role numbers");
_Static_assert((int)SHOW_ROLE_EASY == (int)HUB_API_ROLE_EASY, "role numbers");
_Static_assert((int)SHOW_ROLE_COMMENTARY == (int)HUB_API_ROLE_COMMENTARY, "role numbers");
_Static_assert((int)SHOW_ROLE_SPOKEN == (int)HUB_API_ROLE_SPOKEN, "role numbers");
_Static_assert((int)SHOW_ROLES == (int)HUB_API_ROLES, "role numbers");
_Static_assert(SHOW_LANG_MAX <= sizeof ((hub_api_roles_t *)0)->original_lang, "original_lang fits");
#endif

unsigned hub_ctl_stereo_limit(unsigned cap_now, unsigned room_x10, unsigned cost_x10)
{
    unsigned best = room_x10 == 0 ? cap_now : 0;
    if (room_x10 != 0) {
        /* A stream less never costs more: the best has only stereo streams, so n up to the most stereo streams will do */
        for (unsigned n = 1; n <= ENC_LINK_STEREO_MAX; n++) {
            const unsigned k = enc_link_stereo_fit(n, cost_x10, room_x10, ENC_LINK_MAX_CHANNELS);
            best = k > best ? k : best;
        }
    }
    return best > HUB_API_STREAMS_ALL ? HUB_API_STREAMS_ALL : best;
}

void hub_ctl_stereo_of(const net_mcast_stats_t *st, hub_api_stereo_t *out)
{
    hub_api_stereo_mono(out);
    if (!st->stereo_build) {
        return;
    }
    unsigned room_x10 = 0;
#ifdef NET_MCAST_STEREO_ROOM
    room_x10 = st->encoder_stereo_room_x10;
#endif
    out->cap.phone_streams = (uint8_t)hub_ctl_stereo_limit(st->stereo_cap, room_x10, st->stereo_cost_x10);
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
        out->channels[i] = st->channels_all[i] == 2 ? 2u : 1u; /* net_mcast's 0 (not sent) is the contract's 1 */
#ifdef NET_MCAST_STEREO_ROOM
        out->mono_reason[i] = st->mono_reason_all[i] < HUB_API_MONO_REASONS ? st->mono_reason_all[i]
                                                                            : (uint8_t)HUB_API_MONO_NONE;
#endif
    }
}

void hub_ctl_sources_of(const net_mcast_stats_t *st, hub_api_stream_src_t *all)
{
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
        const uint16_t bit = (uint16_t)(1u << i);
        const bool sent = (st->sent_all & bit) != 0 && (st->encoder_ended & bit) == 0;
        all[i] = (hub_api_stream_src_t){st->source_all[i], st->health_all[i]};
        if (all[i].source == HUB_API_SOURCE_OFF && sent) {
            all[i] = (hub_api_stream_src_t){HUB_API_SOURCE_HUB, HUB_API_HEALTH_OK};
        } else if (all[i].source == HUB_API_SOURCE_HUB && !sent) {
            all[i] = (hub_api_stream_src_t){HUB_API_SOURCE_OFF, HUB_API_HEALTH_OK};
        }
    }
}

void hub_ctl_change_in_of(const net_mcast_stats_t *st, hub_api_change_in_t *in)
{
    in->mcast_running = st->running;
    in->mcast_link_up = st->link_up;
    in->sent_all = st->sent_all;
    in->paused_all = st->paused_all;
    in->start_failed_all = st->start_failed_all;
    in->laptop_all = st->laptop_all;
    in->quiet_all = st->quiet_all;
    in->encoder_all = st->encoder_all;
    in->encoder_ended = st->encoder_ended;
    in->stereo_all = st->stereo_all;
    in->stereo_sent = st->stereo_sent;
    memcpy(in->source_all, st->source_all, sizeof in->source_all);
    memcpy(in->health_all, st->health_all, sizeof in->health_all);
    in->encoder_state = (uint8_t)hub_api_encoder_state(st->encoder_registered, st->encoder_up, st->encoder_adopted,
                                                       st->encoder_losses);
    in->enc_kbps = st->enc_kbps;
}

void hub_ctl_roles_of(const show_profile_t *p, hub_api_roles_t *out)
{
    hub_api_roles_unknown(out);
#ifdef SHOW_HAS_ROLE
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        out->role[i] = p->bcast[i].role < HUB_API_ROLES ? p->bcast[i].role : (uint8_t)HUB_API_ROLE_UNKNOWN;
    }
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        out->role[SHOW_MAX_BROADCASTS + i] =
            p->phone[i].role < HUB_API_ROLES ? p->phone[i].role : (uint8_t)HUB_API_ROLE_UNKNOWN;
    }
    memcpy(out->original_lang, p->original_lang, SHOW_LANG_MAX);
    out->original_lang[SHOW_LANG_MAX - 1] = '\0';
#else
    (void)p;
#endif
}
