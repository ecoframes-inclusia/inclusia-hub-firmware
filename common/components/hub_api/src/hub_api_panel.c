/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_api - the panel: its answer to a hub confirmation, the change counter and its reads (hub_api.h, docs/control-api.md
 * "The panel", ADR-0041; added 2026-11-03). The rules and names here are the ones tools/api_sim writes (sim_panel.py):
 * keep both in step.
 */
#include "hub_api.h"

#include <stdint.h>
#include <string.h>

hub_api_err_t hub_api_pending_answer_check(hub_api_origin_t from, uint32_t id, uint32_t waiting_id)
{
    if (from != HUB_API_FROM_TOUCH) {
        return HUB_API_ERR_NOT_SUPPORTED;
    }
    if (id == 0) {
        return HUB_API_ERR_BAD_ARG;
    }
    return id == waiting_id ? HUB_API_OK : HUB_API_ERR_NOT_FOUND;
}

bool hub_api_change_by_action(hub_api_cmd_t cmd, hub_api_err_t err, bool np_changed, bool cc_complete)
{
    if (err != HUB_API_OK) {
        return false;
    }
    switch (cmd) {
        case HUB_API_CMD_NOW_PLAYING:
            return np_changed;
        case HUB_API_CMD_CAPTION_UPLOAD:
            return cc_complete;
        case HUB_API_CMD_CAPTION_LIVE:
            return false;
        default:
            return true;
    }
}

/* FNV-1a, a byte at a time: a mix-up costs one read at the next 5 s, nothing more. */
static uint32_t mix(uint32_t h, uint32_t v, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; i++) {
        h ^= (v >> (8u * i)) & 0xffu;
        h *= 16777619u;
    }
    return h;
}

uint32_t hub_api_change_sig(const hub_api_change_in_t *in)
{
    uint32_t h = 2166136261u;
    h = mix(h, in->usb_mounted, 1);
    h = mix(h, in->usb_card_decided, 1);
    h = mix(h, in->usb_state, 1);
    for (int i = 0; i < HUB_API_CHANGE_LINKS; i++) {
        h = mix(h, in->link[i].state, 1);
        h = mix(h, in->link[i].link_up, 1);
        h = mix(h, in->link[i].version_mismatch, 1);
        for (int k = 0; k < HUB_API_CHANGE_SLOTS; k++) {
            h = mix(h, in->link[i].slot_state[k], 1);
        }
    }
    h = mix(h, in->mcast_running, 1);
    h = mix(h, in->mcast_link_up, 1);
    h = mix(h, in->sent_all, 2);
    h = mix(h, in->paused_all, 2);
    h = mix(h, in->start_failed_all, 2);
    h = mix(h, in->laptop_all, 2);
    h = mix(h, in->quiet_all, 2);
    h = mix(h, in->encoder_all, 2);
    h = mix(h, in->encoder_ended, 2);
    h = mix(h, in->stereo_all, 2);
    h = mix(h, in->stereo_sent, 2);
    for (int i = 0; i < HUB_API_STREAMS_ALL; i++) {
        h = mix(h, in->source_all[i], 1);
        h = mix(h, in->health_all[i], 1);
    }
    h = mix(h, in->encoder_state, 1);
    h = mix(h, in->enc_kbps, 2);
    h = mix(h, in->card_mounted, 1);
    h = mix(h, in->card_read_only, 1);
    h = mix(h, in->line_state, 1);
    h = mix(h, in->line_stream, 1);
    h = mix(h, (uint8_t)in->line_level_db, 1);
    h = mix(h, in->line_muted, 1);
    h = mix(h, in->querier_state, 1);
    h = mix(h, in->panel_present, 1);
    return h;
}

bool hub_api_change_feed(hub_api_change_t *c, uint32_t sig)
{
    const bool moved = c->have && c->sig != sig;
    c->have = true;
    c->sig = sig;
    return moved;
}

const char *hub_api_querier_state_name(int state)
{
    static const char *const names[] = {"off", "standby", "active"};
    return state >= 0 && state < (int)(sizeof names / sizeof names[0]) ? names[state] : "?";
}

void hub_api_panel_of(uint32_t heard_ms, uint32_t now_ms, hub_api_panel_t *out)
{
    if (heard_ms == 0) {
        *out = (hub_api_panel_t){.present = false, .last_ms = -1};
        return;
    }
    const uint32_t age = now_ms - heard_ms; /* the caller reads heard_ms first, so it is never after now_ms */
    *out = (hub_api_panel_t){.present = age <= HUB_API_PANEL_SILENT_MS,
                             .last_ms = age > (uint32_t)INT32_MAX ? INT32_MAX : (int32_t)age};
}

const char *hub_api_auracast_layout_name(const show_profile_t *p)
{
#ifdef SHOW_HAS_STEREO
    return p != NULL && p->auracast_layout == SHOW_AURACAST_LAYOUT_S ? "S" : "A";
#else
    (void)p;
    return "A";
#endif
}
