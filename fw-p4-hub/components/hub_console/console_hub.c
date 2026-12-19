/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * console_hub - see console_hub.h.
 *
 * Every action goes through hub_ctl_do() with who asks (the cable, or hub_web's LAN client), so
 * hub_ctl applies its guards, writes the texts and journals the request. The snapshot reads hub_ctl
 * (hub_ctl_get_status() for on_air, the routing test and check, profile_source, apply and pending),
 * usb_audio, audio_hub, hub_link, net_mcast and the monitor. It keeps no state of its own: callers on
 * several tasks (hub_console's, hub_web's) may take snapshots at the same time. The log answers read
 * hub_logtap (docs/storage.md "Log tap"), which is safe from every task.
 */
#include "console_hub.h"

#include <stddef.h>
#include <string.h>

#include "audio_hub.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "hub_ctl.h"
#include "hub_link.h"
#include "hub_logtap.h"
#include "hub_storage.h"
#include "sdkconfig.h"
#include "usb_audio.h"
#if CONFIG_HUB_MULTICAST
#include "net_mcast.h"
#endif

static const char *TAG = "hub_console";

/* ---- hub_ctl, called from adapters (hub_ctl.h: front ends never store its functions) ---- */

static hub_api_err_t act(const hub_api_who_t *who, const hub_api_req_t *rq, console_result_t *out)
{
    hub_ctl_result_t r;
    hub_ctl_do(who, rq, &r);
    _Static_assert(sizeof out->message == sizeof r.message && sizeof out->confirm_text >= sizeof r.confirm_text,
                   "console_result_t holds hub_ctl_result_t's texts");
    out->err = r.err;
    memcpy(out->message, r.message, sizeof out->message);
    memcpy(out->confirm_text, r.confirm_text, sizeof r.confirm_text); /* NUL-terminated within */
    out->field = r.field;
    out->line = r.line;
    out->impact = r.impact;
    out->restarts = r.restarts;
    out->apply_id = r.apply_id;
    out->route = r.route;
    out->pending_id = r.pending_id;
    out->bytes = r.bytes;
    out->retry_after_ms = r.retry_after_ms;
    out->now_playing_changed = r.now_playing_changed;
    out->phone_changes = r.phone_changes; /* ADR-0019 */
    out->show_rule = r.show_rule;         /* U16: a static string of hub_api, or NULL */
    out->latency_us = r.latency_us;       /* the Auracast chain (2026-10-24) */
    out->latency_source = r.latency_source;
    out->stored = r.stored;
    out->channels = r.channels;
    out->crowded = r.crowded;
    out->hub_addr = r.hub_addr; /* the hub's address and restart (2026-10-26) */
    out->restart_in_ms = r.restart_in_ms;
    out->cc_complete = r.cc_complete; /* captions on phones (2026-10-29) */
    out->cc_received = r.cc_received;
    out->cc_session = r.cc_session;
    out->cc_film = r.cc_film;
    _Static_assert(sizeof out->cc_lang == sizeof r.cc_lang, "the list's lang");
    memcpy(out->cc_lang, r.cc_lang, sizeof out->cc_lang);
    out->cc_kind = r.cc_kind;
    out->cc_cues = r.cc_cues;
    out->cc_pieces = r.cc_pieces;
    out->cc_live_id = r.cc_live_id;
    return out->err;
}

/* info.captions and status.captions (ADR-0026, 2026-10-29): hub_ctl_get_captions() field by field. Its copy (about
 * 900 bytes) has a frame of its own, after snapshot_hub()'s (about 2.6 KB) returned: the 8 KB tasks' peak stays. */
static __attribute__((noinline)) void captions(console_captions_t *out)
{
    hub_ctl_captions_t cc;
    hub_ctl_get_captions(&cc);
    out->accepts = cc.accepts;
    out->on_air = cc.on_air;
    out->stored_bytes = cc.stored_bytes;
    _Static_assert(sizeof out->session / sizeof out->session[0] == sizeof cc.session / sizeof cc.session[0],
                   "one entry per caption session");
    for (size_t i = 0; i < sizeof cc.session / sizeof cc.session[0]; i++) {
        const hub_ctl_cc_session_t *x = &cc.session[i];
        console_cc_session_t *y = &out->session[i];
        _Static_assert(sizeof y->lang == sizeof x->lang && sizeof y->label == sizeof x->label, "lang, label");
        y->used = x->used;
        y->kind = x->kind;
        memcpy(y->lang, x->lang, sizeof y->lang);
        memcpy(y->label, x->label, sizeof y->label);
        y->film = x->film;
        y->hash = x->hash;
        y->bytes = x->bytes;
        y->cues = x->cues;
        y->pieces = x->pieces;
        y->air = x->air;
        y->plays = x->plays;
    }
    out->upload = cc.upload;
    out->upload_session = cc.upload_session;
    out->upload_received = cc.upload_received;
    out->upload_size = cc.upload_size;
    out->have_timeline = cc.have_timeline;
    out->timeline = cc.timeline;
    out->kind_ad = cc.kind_ad; /* audio description lists (2026-10-29) */
}

static hub_api_err_t profile_list(hub_storage_profile_info_t *out, int max, int *total)
{
    return hub_ctl_profile_list(out, max, total);
}

static hub_api_err_t profile_read(const char *name, char *buf, size_t cap, size_t *len)
{
    return hub_ctl_profile_read(name, buf, cap, len);
}

static hub_api_err_t laptop_key(const hub_api_who_t *who, hub_api_laptop_key_t *out)
{
    return hub_ctl_get_laptop_key(who, out); /* journals the read, never the key */
}

static hub_api_err_t listeners(int stream, unsigned n, hub_api_lsn_answer_t *out)
{
    return hub_ctl_get_listeners(stream, n, out); /* a read: hub_ctl does not journal it */
}

/* A request that never reached hub_ctl (console_api's own refusals): journaled as hub_ctl does. */
static void journal(const char *line)
{
    ESP_LOGI(TAG, "journal: %s", line);
    (void)hub_storage_journal_line(line);
}

/* ---- the snapshot ---- */

static void copy_meter(console_meter_t *m, float rms, float peak, float hold, uint32_t clips, bool clipping,
                       bool silent)
{
    *m = (console_meter_t){rms, peak, hold, clips, clipping, silent};
}

static __attribute__((noinline)) void snapshot_hub(console_snapshot_t *s)
{
    /* Everything before the answers' scratch; locals on the caller's stack (about 2.6 KB). */
    memset(s, 0, offsetof(console_snapshot_t, files));
    s->change_count = hub_ctl_change_count(); /* before anything else: console_api.h, panel_fields */

    s->firmware = esp_app_get_description()->version;
    /* The card of this boot (ADR-0011: the usbauto build picks it at run time; fixed within a boot). The USB
     * channels the router takes, as hub_ctl counts them: all 16 on the 16-channel card's wide path (hub16,
     * ADR-0020), where usb_audio_channels() stays 8. */
#if CONFIG_AUDIO_HUB_WIDE16
    s->usb_channels = usb_audio_wire_channels();
#else
    s->usb_channels = usb_audio_channels();
#endif
    s->usb_card = usb_audio_product();
    s->usb_port = usb_audio_port();
    s->usb_card_provisional = !usb_audio_card_decided();
#if CONFIG_HUB_MONITOR_OUT
    s->has_monitor_out = true;
#endif
#if CONFIG_HUB_MULTICAST
    s->has_multicast = true;
#endif
    s->pin_set = hub_ctl_pin_set(); /* the LAN's PIN; the cable needs none */
    s->lan_open = hub_ctl_lan_open(); /* ADR-0013: describes the hub, so the cable reports it too */
    hub_ctl_get_venue(&s->venue);
    hub_ctl_get_direct_setting(&s->direct_setting); /* ADR-0014: the setting (info.direct) */

    s->uptime_ms = (uint64_t)(esp_timer_get_time() / 1000);
    hub_ctl_status_t st;
    hub_ctl_get_status(&st);
    s->state = st.state;
    s->on_air = st.on_air;
    s->routing_test = st.routing_test;
    s->check_running = st.check_running;
    s->check_windows = st.check_windows;
    _Static_assert(sizeof s->source >= sizeof st.profile_source, "profile source");
    memcpy(s->source, st.profile_source, sizeof st.profile_source);
    s->profile_source = "default";
    s->apply.id = st.apply.id;
    memcpy(s->apply.what, st.apply.what, sizeof s->apply.what);
    s->apply.started_ms = st.apply.started_ms;
    s->apply.finished_ms = st.apply.finished_ms;
    for (int i = 0; i < CONSOLE_LINKS && i < HUB_CTL_BOARDS; i++) {
        s->apply.board[i] = st.apply.board[i];
    }
    s->pending.id = st.pending.id;
    s->pending.cmd = st.pending.cmd;
    memcpy(s->pending.what, st.pending.what, sizeof s->pending.what);
    memcpy(s->pending.who, st.pending.who, sizeof s->pending.who);
    s->pending.expires_ms = st.pending.expires_ms;
    s->result_id = st.result_id;
    s->result = st.result;

    hub_ctl_get_profile(&s->profile);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        int ch, ch2;
        hub_ctl_get_route(i, &ch, &ch2);
        s->route[i] = (hub_api_route_t){.ch = (int8_t)ch, .ch2 = (int8_t)ch2};
    }
    hub_ctl_get_findings(s->finding);

    usb_audio_status_t us;
    usb_audio_get_status(&us);
    s->usb_mounted = us.mounted;
    audio_hub_stats_t a;
    audio_hub_get_stats(&a);
    s->usb_state = a.state == HUB_IN_RUN       ? CONSOLE_USB_STREAMING
                   : a.state == HUB_IN_PREFILL ? CONSOLE_USB_BUFFERING
                                               : CONSOLE_USB_IDLE;
    s->fifo_us = a.fifo_us;
    s->fb_millihz = a.fb_millihz;
    s->underruns = a.underruns;
    for (int ch = 0; ch < ROUTER_MAX_IN_CH; ch++) {
        copy_meter(&s->in[ch], a.rms_dbfs[ch], a.peak_dbfs[ch], a.hold_dbfs[ch], a.clips[ch], a.clipping[ch],
                   a.silent[ch]);
    }
#if CONFIG_AUDIO_HUB_WIDE16
    for (int ch = ROUTER_MAX_IN_CH; ch < ROUTER_MAX_IN_CH_ALL; ch++) { /* USB 9..16: the wide path's meters */
        copy_meter(&s->in[ch], a.in16_rms_dbfs[ch], a.in16_peak_dbfs[ch], a.in16_hold_dbfs[ch], a.in16_clips[ch],
                   a.in16_clipping[ch], a.in16_silent[ch]);
    }
#endif
    for (int bus = 0; bus < ROUTER_BUSES; bus++) {
        for (int side = 0; side < ROUTER_SIDES; side++) {
            copy_meter(&s->out[bus * ROUTER_SIDES + side], a.out_rms_dbfs[bus][side], a.out_peak_dbfs[bus][side],
                       a.out_hold_dbfs[bus][side], a.out_clips[bus][side], a.out_clipping[bus][side],
                       a.out_silent[bus][side]);
        }
    }

    for (int i = 0; i < CONSOLE_LINKS && i < HUB_LINKS; i++) {
        hub_s31_info_t h;
        hub_link_get(i, &h);
        console_tx_t *t = &s->tx[i];
        t->state = hub_link_state_name(h.state);
        t->link_up = h.link_up;
        t->version_mismatch = h.version_mismatch;
        t->link_downs = h.link_downs;
        t->retransmits = h.retransmits;
        t->rejected = h.config_rejects;
        t->have_info = h.have_info;
        t->info = h.info;
        t->have_status = h.have_status;
        t->status = h.status;
        t->status_age_ms = h.status_age_ms;
        memcpy(t->last_event, h.last_event, sizeof t->last_event);
    }

#if CONFIG_HUB_MULTICAST
    net_mcast_stats_t m;
    net_mcast_get_stats(&m);
    s->mcast.eth_up = m.link_up;
    s->mcast.running = m.running;
    s->mcast.ip_ok = m.ip_ok;
    s->mcast.ip = m.ip_addr;
    s->mcast.dropped_blocks = m.dropped_blocks;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        s->mcast.packets[i] = m.packets_sent[i];
        s->mcast.errors[i] = m.send_errors[i];
    }
#endif

    hub_ctl_monitor_t mon;
    hub_ctl_get_monitor(&mon);
    s->monitor = (console_monitor_t){mon.ready, mon.channel, mon.broadcast, mon.no_source, mon.volume};

    hub_ctl_get_direct(&s->direct); /* the phones listening now (status.direct) */
    hub_ctl_card_t card;
    hub_ctl_get_card(&card);
    s->microsd_mounted = card.mounted;
    s->microsd_read_only = card.read_only;
    hub_ctl_get_presentation(&s->presentation); /* the presentation time held now (status.presentation) */
    s->now_playing = hub_ctl_get_now_playing(&s->np); /* the Show Player's last report (status.now_playing) */
    /* ADR-0019: false = none in use, no such fields; all twelve [phone.N] since 2026-10-07 (console_api writes 4
     * or 12 entries of them) */
    s->phone_streams = hub_ctl_get_phone_streams_all(s->phone);

    /* ADR-0023, ADR-0025: the laptop input, the plan, the laptop and each stream's source and health */
    s->plan_fields = true;
    hub_ctl_get_laptop_input(&s->laptop_input);
    hub_ctl_plan_t plan;
    hub_ctl_get_plan(&plan);
    s->plan = plan.plan;
    s->laptop = plan.laptop;
    _Static_assert(sizeof s->stream == sizeof plan.stream_all, "one source and health per stream, all sixteen");
    memcpy(s->stream, plan.stream_all, sizeof s->stream);

    /* ADR-0035: the encoder card's share of the plan, its state and the flag for info.features.encoder_card */
    s->encoder_fields = true;
    s->encoder_card = hub_ctl_encoder_card_supported();
    s->card = plan.card;
    s->encoder = plan.encoder;
    s->encoder_ended = plan.encoder_ended;
    _Static_assert(sizeof s->encoder_late == sizeof plan.encoder_late, "the card's late frames, per stream");
    memcpy(s->encoder_late, plan.encoder_late, sizeof s->encoder_late);

    /* ADR-0028: the audio task's health (status.audio) and the kit's load, each stream's sound (status.load) */
    s->audio_fields = true;
    hub_ctl_get_stall(&s->stall);
    s->load_fields = true;
    hub_ctl_load_t load;
    hub_ctl_get_load(&load);
    s->load = load.load;
    _Static_assert(sizeof s->sound == sizeof load.sound && sizeof s->shared_with == sizeof load.shared_with,
                   "one sound and leader per stream");
    memcpy(s->sound, load.sound, sizeof s->sound);
    memcpy(s->shared_with, load.shared_with, sizeof s->shared_with);
    s->tap_overruns = load.tap_overruns;
    s->late_blocks = load.late_blocks;
    s->log_lines_lost = load.log_lines_lost;

    /* ADR-0034: the phones' reports, the totals for status.listeners and the flag for info.features.listeners */
    s->listeners_fields = true;
    s->listeners_supported = hub_ctl_listeners_supported();
    hub_ctl_get_listeners_summary(&s->listeners);

    /* The Auracast chain (2026-10-24): the channel-map setting (status.chan_map); the transmitters' appended STATUS
     * fields are in tx[].status, the path latencies in presentation (hub_ctl_get_presentation() above) */
    s->chain_fields = true;
    hub_ctl_get_chan_map_setting(&s->chan_map);

    /* The hub's address and restart (2026-10-26): info.venue's hub_* keys are s->venue's (read above), the rest is
     * info.features.hub_address / restart and status.network */
    s->net_fields = true;
    s->net_supported = hub_ctl_network_supported();
    hub_ctl_get_network(&s->network);
}

static void snapshot(console_snapshot_t *s)
{
    snapshot_hub(s);
    /* Captions on phones (ADR-0026, 2026-10-29): info.captions and status.captions */
    s->captions_fields = true;
    captions(&s->captions);
    /* Audio description lists and each version's role (2026-10-29): info.captions.kinds, role, original_lang */
    s->ad_fields = true;
    hub_ctl_get_roles(&s->roles);
    /* Stereo, the hub's id and the line out (ADR-0036, 2026-11-02): the versions' stereo / usb_channel_r come from
     * s->profile (hub_ctl_get_profile() above) */
    s->stereo_fields = true;
    hub_ctl_get_stereo(&s->stereo);
    hub_ctl_get_hub_id(s->hub_id);
    hub_ctl_get_line_out(&s->line_info, &s->line_now);
    /* The panel (ADR-0041, 2026-11-03); s->change_count was taken first */
    s->panel_fields = true;
    hub_ctl_get_panel(&s->panel);
    hub_ctl_get_querier(&s->querier);
    /* The hall's own pair (2026-11-04): status.profile.line_out from s->profile's [line_out] */
#ifdef SHOW_HAS_LINE_OUT
    s->hall_fields = true;
#endif
}

static const console_hub_t HUB = {
    .snapshot = snapshot,
    .journal = journal,
    .act = act,
    .profile_list = profile_list,
    .profile_read = profile_read,
    .log_started = hub_logtap_started,
    .log_end_seq = hub_logtap_end_seq,
    .log_tail_seq = hub_logtap_tail_seq,
    .log_read = hub_logtap_read,
    .laptop_key = laptop_key,
    .listeners = listeners,
    .cached = hub_ctl_answer_cached,              /* GET status and info: one build per age (2026-10-26) */
    .profile_source = hub_ctl_get_profile_source, /* GET /profiles without a status snapshot */
};

const console_hub_t *console_hub(void)
{
    return &HUB;
}
