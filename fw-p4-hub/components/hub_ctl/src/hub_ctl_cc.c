/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_ctl's side of net_mcast's caption API (ADR-0026): see hub_ctl_cc.h. Pure C over net_mcast's three calls, also
 * built for the host tests (tests/host: test/test_hub_ctl_cc.c fakes them).
 */
#include "hub_ctl_cc.h"

#include <stdio.h>
#include <string.h>

#include "net_proto.h"

/* The report's numbers go to net_mcast unchanged: the API's reasons and rate limit are net_proto's. */
_Static_assert((int)HUB_API_CC_TICK == (int)NP_CAPTION_REASON_TICK && (int)HUB_API_CC_SEEK == (int)NP_CAPTION_REASON_SEEK &&
                   (int)HUB_API_CC_PAUSE == (int)NP_CAPTION_REASON_PAUSE &&
                   (int)HUB_API_CC_PLAY == (int)NP_CAPTION_REASON_PLAY &&
                   (int)HUB_API_CC_FILM == (int)NP_CAPTION_REASON_FILM &&
                   (int)HUB_API_CC_PLAY_NOW == (int)NP_CAPTION_REASON_PLAY_NOW &&
                   (int)HUB_API_CC_STOP == (int)NP_CAPTION_REASON_STOP,
               "hub_api's now_playing reasons are net_proto's timeline reasons");
_Static_assert(HUB_API_CC_RATE_MAX == NP_CAPTION_RATE_MAX, "the API's rate limit is net_mcast's");
_Static_assert(HUB_API_CC_SESSIONS == NET_MCAST_CAPTION_SESSIONS, "hub_ctl and net_mcast count the same sessions");
_Static_assert((int)HUB_API_CC_SUBTITLES == (int)NP_CAPTION_KIND_SUBTITLES && (int)HUB_API_CC_SDH == (int)NP_CAPTION_KIND_SDH &&
                   (int)HUB_API_CC_LIVE == (int)NP_CAPTION_KIND_LIVE,
               "hub_api's caption kinds are net_proto's");
#ifdef NP_CAPTION_HAS_AD
_Static_assert((int)HUB_API_CC_AD == (int)NP_CAPTION_KIND_AD && HUB_API_CC_CUE_DESCRIPTION == NP_CAPTION_CUE_DESCRIPTION,
               "hub_api's AD list kind and description cue kind are net_proto's");
#endif
#ifdef NP_ROLE_MAX /* the versions' roles go to a=x-role as they are (p4-mcast, 2026-10-29) */
_Static_assert((int)HUB_API_ROLE_UNKNOWN == (int)NP_ROLE_UNKNOWN && (int)HUB_API_ROLE_AD == (int)NP_ROLE_AD &&
                   (int)HUB_API_ROLE_SPOKEN == (int)NP_ROLE_SPOKEN && HUB_API_ROLES == NP_ROLE_MAX + 1,
               "hub_api's version roles are net_proto's np_role_t");
#endif

static void put_msg(char *msg, size_t cap, const char *text)
{
    if (msg != NULL && cap > 0) {
        snprintf(msg, cap, "%s", text);
    }
}

static hub_api_err_t set_err(esp_err_t e, char *msg, size_t cap)
{
    switch (e) {
        case ESP_OK:
            return HUB_API_OK;
        case ESP_ERR_INVALID_ARG:
            put_msg(msg, cap, "session: 1..8");
            return HUB_API_ERR_BAD_ARG;
        case ESP_ERR_NO_MEM:
            put_msg(msg, cap, "No memory for this caption list.");
            return HUB_API_ERR_BUSY;
        default:
            put_msg(msg, cap, HUB_CTL_CC_OFF_TEXT);
            return HUB_API_ERR_NOT_SUPPORTED;
    }
}

hub_api_err_t hub_ctl_cc_kind_check(bool ad_build, const uint8_t *list, size_t len, char *msg, size_t cap)
{
    if (!ad_build && list != NULL && len > 7 && list[7] == HUB_API_CC_AD) {
        put_msg(msg, cap, HUB_CTL_CC_AD_OFF_TEXT);
        return HUB_API_ERR_NOT_SUPPORTED;
    }
    return HUB_API_OK;
}

hub_api_err_t hub_ctl_cc_list(bool build, uint8_t session, const char *label, const uint8_t *list, size_t len,
                              char *msg, size_t cap)
{
    if (!build) {
        put_msg(msg, cap, HUB_CTL_CC_OFF_TEXT);
        return HUB_API_ERR_NOT_SUPPORTED;
    }
    const hub_api_err_t k = hub_ctl_cc_kind_check(HUB_CTL_CC_AD_BUILD, list, len, msg, cap);
    if (k != HUB_API_OK) {
        return k; /* nothing called: net_mcast would refuse the header */
    }
    net_mcast_caption_info_t info;
    memset(&info, 0, sizeof info);
    const esp_err_t e = net_mcast_caption_set(session, label, list, len, &info);
    if (e == ESP_ERR_INVALID_ARG && info.error != 0) { /* the list breaks a rule of np_caption_list_check() */
        if (msg != NULL && cap > 0) {
            snprintf(msg, cap, "caption list: %s at byte %lu", np_caption_error_name(info.error),
                     (unsigned long)info.offset);
        }
        return HUB_API_ERR_INVALID;
    }
    return set_err(e, msg, cap);
}

hub_api_err_t hub_ctl_cc_end(bool build, uint8_t session)
{
    if (!build) {
        return HUB_API_ERR_NOT_SUPPORTED;
    }
    return set_err(net_mcast_caption_set(session, NULL, NULL, 0, NULL), NULL, 0);
}

hub_api_err_t hub_ctl_cc_live(bool build, const char *lang, const char *label, const hub_api_cc_req_t *rq,
                              const char **field, char *msg, size_t cap)
{
    if (field != NULL) {
        *field = NULL;
    }
    if (!build) {
        put_msg(msg, cap, HUB_CTL_CC_OFF_TEXT);
        return HUB_API_ERR_NOT_SUPPORTED;
    }
    const bool text = !rq->clear;
    const esp_err_t e = net_mcast_caption_live(lang, label, rq->cue_kind,
                                               text && rq->speaker[0] != '\0' ? rq->speaker : NULL,
                                               text ? rq->line1 : NULL,
                                               text && rq->line2[0] != '\0' ? rq->line2 : NULL, rq->show_ms);
    switch (e) {
        case ESP_OK:
            return HUB_API_OK;
        case ESP_ERR_INVALID_ARG: { /* hub_api_cc_parse() checked the text: left is the language */
            const bool lang_ok = lang != NULL && strlen(lang) == 3;
            if (field != NULL) {
                *field = lang_ok ? "line1" : "lang";
            }
            put_msg(msg, cap, lang_ok ? "line1: text the cue rules refuse" : "lang: ISO 639-3, 3 letters a-z");
            return HUB_API_ERR_BAD_ARG;
        }
        case ESP_ERR_NO_MEM:
            put_msg(msg, cap, HUB_CTL_CC_LIVE_BUSY_TEXT);
            return HUB_API_ERR_BUSY;
        default:
            put_msg(msg, cap, HUB_CTL_CC_OFF_TEXT);
            return HUB_API_ERR_NOT_SUPPORTED;
    }
}

void hub_ctl_cc_report_of(const hub_api_np_report_t *rep, net_mcast_caption_report_t *out)
{
    memset(out, 0, sizeof *out);
    const uint8_t st = rep->state;
    uint8_t state = st == HUB_API_NP_PLAYING || st == HUB_API_NP_BLACKOUT ? NP_CAPTION_PLAYING
                    : st == HUB_API_NP_PAUSED                             ? NP_CAPTION_PAUSED
                                                                          : NP_CAPTION_STOPPED;
    if (rep->film == 0) {
        state = NP_CAPTION_STOPPED; /* no cue list's film: the phones show nothing */
    }
    out->state = state;
    out->film = state == NP_CAPTION_STOPPED ? 0 : rep->film;
    out->position_ms = state == NP_CAPTION_STOPPED ? 0 : rep->position_ms;
    out->rate = state == NP_CAPTION_PLAYING ? rep->rate : 0;
    out->reason = st == HUB_API_NP_OFF ? NP_CAPTION_REASON_STOP : rep->reason;
    out->epoch = rep->epoch;
    out->usb_pos = rep->epoch != 0 ? rep->usb_pos : 0;
}

esp_err_t hub_ctl_cc_position(bool build, const hub_api_np_report_t *rep)
{
    if (!build) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    net_mcast_caption_report_t r;
    hub_ctl_cc_report_of(rep, &r);
    return net_mcast_caption_position(&r);
}

void hub_ctl_cc_air(bool build, const net_mcast_stats_t *st, hub_ctl_captions_t *out)
{
    memset(&out->net, 0, sizeof out->net);
    out->accepts = build;
    out->kind_ad = build && HUB_CTL_CC_AD_BUILD;
    out->on_air = build && st->cc_on && st->running;
    const uint8_t live_only = (uint8_t)(st->cc_sessions & ~st->cc_lists);
    for (int i = 0; i < HUB_API_CC_SESSIONS; i++) {
        hub_ctl_cc_session_t *s = &out->session[i];
        const uint8_t bit = (uint8_t)(1u << i);
        bool air = false;
        if (out->on_air && s->used) {
            air = s->kind == HUB_API_CC_LIVE ? (st->cc_sessions & bit) != 0 || live_only != 0
                                             : (st->cc_sessions & st->cc_lists & bit) != 0;
        }
        s->air = air ? 1 : 0;
    }
    if (!build) {
        return;
    }
    if (out->have_timeline && st->cc_report && st->cc_approx) {
        out->timeline.approx = true; /* an epoch net_mcast could not place on its tap */
    }
    out->net = (hub_ctl_cc_net_t){
        .sessions = st->cc_sessions,
        .lists = st->cc_lists,
        .list_bytes = st->cc_list_bytes,
        .pieces = st->cc_pieces,
        .timelines = st->cc_timelines,
        .live = st->cc_live,
        .push = st->cc_push,
        .send_errors = st->cc_send_errors,
        .report = st->cc_report,
        .report_approx = st->cc_approx,
        .report_stale = st->cc_stale,
        .report_state = st->cc_state,
        .report_film = st->cc_film,
        .report_position_ms = st->cc_position_ms,
    };
}
