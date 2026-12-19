/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* panel_ops: see panel_ops.h. The job tools/ui_sim/sim_fake.c does in the preview. Gaps of the API today (the map):
 * get_querier_line reads "" until status.network.querier lands; answer_pending sends p4-ctl's pending_answer, which a hub of
 * before answers NOT_FOUND. The local copy's structs are hub_ui's own types, so most of this is a copy under the lock. */
#include "panel_ops.h"

#include <stdio.h>
#include <string.h>

#include "panel_store.h"

#define NO_ANSWER "hub not answering" /* until hub_ui has its own text for it (screen's part) */

static panel_sender_t s_sender;
static panel_want_fn_t s_want_listeners;

static bool send_act(panel_act_kind_t kind, int64_t a, int64_t b, int64_t c, bool wait, char *err, size_t err_len)
{
    const panel_action_t act = {kind, a, b, c};
    if (s_sender == NULL) {
        if (err != NULL && err_len > 0) {
            snprintf(err, err_len, NO_ANSWER);
        }
        return false;
    }
    return s_sender(&act, wait, err, err_len);
}

/* ---- actions ---- */

static void op_set_on_air(bool on_air)
{
    send_act(PANEL_ACT_ON_AIR, on_air, 0, 0, false, NULL, 0);
}

static void op_set_show_mode(bool show)
{
    send_act(PANEL_ACT_SHOW_MODE, show, 0, 0, false, NULL, 0);
}

static void op_routing_test(bool on)
{
    send_act(PANEL_ACT_ROUTING_TEST, on, 0, 0, false, NULL, 0);
}

static void op_monitor_select(int usb_channel)
{
    send_act(PANEL_ACT_MONITOR_CH, usb_channel, 0, 0, false, NULL, 0);
}

static void op_monitor_select_broadcast(int index)
{
    send_act(PANEL_ACT_MONITOR_BC, index, 0, 0, false, NULL, 0);
}

static void op_monitor_set_volume(int volume)
{
    send_act(PANEL_ACT_VOLUME, volume, 0, 0, false, NULL, 0);
}

static bool op_reload_profile(char *err, size_t len)
{
    return send_act(PANEL_ACT_RELOAD, 0, 0, 0, true, err, len);
}

static bool op_set_route(int index, int ch, int ch2)
{
    return send_act(PANEL_ACT_ROUTE, index, ch, ch2, true, NULL, 0);
}

static bool op_apply_suggestion(int index)
{
    return send_act(PANEL_ACT_APPLY, index, 0, 0, true, NULL, 0);
}

static void op_dismiss_finding(int index)
{
    send_act(PANEL_ACT_DISMISS, index, 0, 0, false, NULL, 0);
}

static bool op_reset_routes(void)
{
    return send_act(PANEL_ACT_ROUTES_RESET, 0, 0, 0, true, NULL, 0);
}

static bool op_answer_pending(uint32_t id, bool confirm)
{
    return send_act(PANEL_ACT_ANSWER_PENDING, id, confirm, 0, true, NULL, 0);
}

/* ---- reads ---- */

static void op_get_profile(show_profile_t *out)
{
    *out = panel_store_lock()->s.profile;
    panel_store_unlock();
}

static void op_get_route(int index, int *ch, int *ch2)
{
    *ch = *ch2 = -1;
    if (index >= 0 && index < SHOW_MAX_BROADCASTS) {
        const panel_copy_t *c = panel_store_lock();
        *ch = c->s.route_ch[index];
        *ch2 = c->s.route_ch2[index];
        panel_store_unlock();
    }
}

static void op_get_finding(int index, hub_ui_finding_t *out)
{
    memset(out, 0, sizeof *out);
    out->sug_ch = out->sug_ch2 = -1;
    if (index >= 0 && index < SHOW_MAX_BROADCASTS) {
        *out = panel_store_lock()->s.finding[index];
        panel_store_unlock();
    }
}

static void op_get_monitor(hub_ui_monitor_t *out)
{
    *out = panel_store_lock()->s.monitor;
    panel_store_unlock();
}

static void op_get_pending(hub_ui_pending_t *out)
{
    const uint64_t now = panel_store_now_ms();
    panel_model_pending(panel_store_lock(), now, out);
    panel_store_unlock();
}

static void op_get_card(hub_ui_card_t *out)
{
    *out = panel_store_lock()->s.card;
    panel_store_unlock();
}

static void op_get_direct_setting(hub_ui_direct_setting_t *out)
{
    *out = panel_store_lock()->i.direct;
    panel_store_unlock();
}

static bool op_get_now_playing(hub_api_np_view_t *out)
{
    const uint64_t now = panel_store_now_ms();
    const bool have = panel_model_now_playing(panel_store_lock(), now, out);
    panel_store_unlock();
    return have;
}

static bool op_get_phone_streams(hub_api_phone_live_t out[SHOW_MAX_PHONE_STREAMS])
{
    const panel_copy_t *c = panel_store_lock();
    memcpy(out, c->s.phones, SHOW_MAX_PHONE_STREAMS * sizeof out[0]);
    const bool in_use = c->s.phones_in_use;
    panel_store_unlock();
    return in_use;
}

static bool op_get_phone_streams_all(hub_api_phone_live_t out[SHOW_MAX_PHONE_STREAMS_ALL])
{
    const panel_copy_t *c = panel_store_lock();
    memcpy(out, c->s.phones, SHOW_MAX_PHONE_STREAMS_ALL * sizeof out[0]);
    const bool in_use = c->s.phones_in_use;
    panel_store_unlock();
    return in_use;
}

static void op_get_plan(hub_ui_plan_t *out)
{
    *out = panel_store_lock()->s.plan;
    panel_store_unlock();
}

static void op_get_listeners_summary(hub_api_lsn_summary_t *out)
{
    *out = panel_store_lock()->s.listeners;
    panel_store_unlock();
}

static void op_get_presentation(hub_api_presentation_t *out)
{
    *out = panel_store_lock()->s.presentation;
    panel_store_unlock();
}

static void op_get_captions(hub_ui_captions_t *out)
{
    panel_model_captions(panel_store_lock(), out);
    panel_store_unlock();
}

static void op_get_network(hub_api_net_t *out)
{
    *out = panel_store_lock()->s.network;
    panel_store_unlock();
}

static bool op_get_listeners_view(hub_api_lsn_view_t *out)
{
    if (s_want_listeners != NULL) {
        s_want_listeners(); /* the link reads them only while a page asks */
    }
    const panel_copy_t *c = panel_store_lock();
    const bool on = c->have_listeners && c->l.on;
    if (on) {
        *out = c->l.view;
    } else {
        memset(out, 0, sizeof *out);
    }
    panel_store_unlock();
    return on;
}

static void op_get_querier_line(char *out, size_t size)
{
    snprintf(out, size, "%s", panel_store_lock()->s.querier_line);
    panel_store_unlock();
}

static void op_get_hub_id(char out[HUB_API_HUB_ID_MAX])
{
    snprintf(out, HUB_API_HUB_ID_MAX, "%s", panel_store_lock()->i.hub_id);
    panel_store_unlock();
}

static void op_get_profile_source(char *out, size_t size)
{
    snprintf(out, size, "%s", panel_store_lock()->s.profile_source);
    panel_store_unlock();
}

static const hub_ui_ops_t s_ops = {
    .set_on_air = op_set_on_air,
    .set_show_mode = op_set_show_mode,
    .routing_test = op_routing_test,
    .monitor_select = op_monitor_select,
    .reload_profile = op_reload_profile,
    .get_profile = op_get_profile,
    .set_route = op_set_route,
    .get_route = op_get_route,
    .get_finding = op_get_finding,
    .apply_suggestion = op_apply_suggestion,
    .dismiss_finding = op_dismiss_finding,
    .reset_routes = op_reset_routes,
    .monitor_select_broadcast = op_monitor_select_broadcast,
    .monitor_set_volume = op_monitor_set_volume,
    .get_monitor = op_get_monitor,
    .get_pending = op_get_pending,
    .answer_pending = op_answer_pending,
    .get_card = op_get_card,
    .get_direct_setting = op_get_direct_setting,
    .get_now_playing = op_get_now_playing,
    .get_phone_streams = op_get_phone_streams,
    .get_plan = op_get_plan,
    .get_phone_streams_all = op_get_phone_streams_all,
    .get_listeners_summary = op_get_listeners_summary,
    .get_presentation = op_get_presentation,
    .get_captions = op_get_captions,
    .get_network = op_get_network,
    .get_listeners_view = op_get_listeners_view,
    .get_querier_line = op_get_querier_line,
    .get_hub_id = op_get_hub_id,
    .get_profile_source = op_get_profile_source,
};

const hub_ui_ops_t *panel_ops_get(panel_sender_t sender)
{
    s_sender = sender;
    return &s_ops;
}

void panel_ops_set_listeners_hook(panel_want_fn_t fn)
{
    s_want_listeners = fn;
}
