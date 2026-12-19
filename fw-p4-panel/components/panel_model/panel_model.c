/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* panel_model: the control API's answers as hub_ui's structs. The fields' meanings: docs/control-api.md, "Status snapshot"
 * and the sections it links; the writer they mirror: fw-p4-hub/components/hub_console/src/console_api.c. */
#include "panel_model.h"

#include <stdio.h>
#include <string.h>

#include "panel_json.h"

#define FLOOR_DB (-120.0f) /* DSP_DBFS_FLOOR: what the router reports for digital silence */
#define NAME_SEARCH 32     /* more than any of the API's lists of names */

/* ---- small readers ---- */

static uint32_t round_u32(double v)
{
    return v <= 0.0 ? 0u : v >= 4294967295.0 ? 4294967295u : (uint32_t)(v + 0.5);
}

static int32_t round_i32(double v)
{
    return v >= 0.0 ? (int32_t)(v + 0.5) : (int32_t)(v - 0.5);
}

static uint32_t get_u32(const pj_t *o, const char *key)
{
    return round_u32(pj_get_num(o, key, 0.0));
}

static uint16_t get_u16(const pj_t *o, const char *key)
{
    const uint32_t v = get_u32(o, key);
    return v > 65535u ? 65535u : (uint16_t)v;
}

static uint8_t get_u8(const pj_t *o, const char *key)
{
    const uint32_t v = get_u32(o, key);
    return v > 255u ? 255u : (uint8_t)v;
}

static int8_t get_i8(const pj_t *o, const char *key, int dflt)
{
    const int64_t v = pj_get_int(o, key, dflt);
    return (int8_t)(v < -128 ? -128 : v > 127 ? 127 : v);
}

static float get_db(const pj_t *o, const char *key)
{
    return (float)pj_get_num(o, key, (double)FLOOR_DB);
}

/* The number of a name: the first n for which name_of(n) is what the field says. dflt if none (a word of a later hub). */
static int name_to_int(const pj_t *o, const char *key, const char *(*name_of)(int), int dflt)
{
    pj_t v;
    if (!pj_get(o, key, &v)) {
        return dflt;
    }
    for (int n = 0; n < NAME_SEARCH; n++) {
        if (pj_str_is(&v, name_of(n))) {
            return n;
        }
    }
    return dflt;
}

/* The element i of array `key` of `o`; false past the end. */
static bool get_at(const pj_t *arr, size_t i, pj_t *out)
{
    pj_iter_t it;
    pj_iter(arr, &it);
    for (size_t k = 0; pj_next(&it, out); k++) {
        if (k == i) {
            return true;
        }
    }
    out->p = out->end = NULL;
    return false;
}

/* "a.b.c.d" or "a.b.c.d:port" into four bytes. */
static bool parse_addr(const char *s, uint8_t ip[4], uint16_t *port)
{
    unsigned a, b, c, d, p = 0;
    const int n = sscanf(s, "%u.%u.%u.%u:%u", &a, &b, &c, &d, &p);
    if (n < 4 || a > 255u || b > 255u || c > 255u || d > 255u || p > 65535u) {
        return false;
    }
    ip[0] = (uint8_t)a;
    ip[1] = (uint8_t)b;
    ip[2] = (uint8_t)c;
    ip[3] = (uint8_t)d;
    if (port != NULL) {
        *port = (uint16_t)p;
    }
    return true;
}

/* A dotted quad as hub_api_net_t holds it: network byte order, whatever the CPU. "" or anything else: 0. */
static uint32_t get_ip_net(const pj_t *o, const char *key)
{
    char s[24];
    uint8_t ip[4];
    uint32_t out = 0;
    pj_get_str(o, key, s, sizeof s);
    if (parse_addr(s, ip, NULL)) {
        memcpy(&out, ip, sizeof out);
    }
    return out;
}

static void get_group(const pj_t *v, show_mcast_group_t *g)
{
    char s[24];
    if (pj_str(v, s, sizeof s)) {
        (void)parse_addr(s, g->ip, &g->port);
    }
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* Wrappers: the name functions that take an enum or a byte. */
static const char *net_mode_name(int n)
{
    return hub_api_net_mode_name((hub_api_net_mode_t)n);
}

static const char *net_from_name(int n)
{
    return hub_api_net_from_name((hub_api_net_from_t)n);
}

static const char *path_source_name(int n)
{
    return hub_api_path_source_name((hub_api_path_source_t)n);
}

static const char *phone_air_name(int n)
{
    return hub_api_phone_air_name((hub_api_phone_air_t)n);
}

static const char *tx_input_name(int n)
{
    return hub_api_tx_input_name((uint8_t)n);
}

static const char *slot_state_name(int n)
{
    static const char *const NAMES[] = {"off", "starting", "on_air", "error"};
    return n >= 0 && n < 4 ? NAMES[n] : "?";
}

static const char *s31_state_name(int n)
{
    static const char *const NAMES[] = {"offline", "handshake", "configuring", "ready"};
    return n >= 0 && n < 4 ? NAMES[n] : "?";
}

/* ---- the profile ---- */

static void read_bcast(const pj_t *v, show_broadcast_t *b)
{
    b->enabled = pj_get_bool(v, "enabled", false);
    pj_get_str(v, "name", b->name, sizeof b->name);
    pj_get_str(v, "lang", b->lang, sizeof b->lang);
    pj_get_str(v, "program_info", b->program_info, sizeof b->program_info);
    pj_get_str(v, "preset", b->preset, sizeof b->preset);
    b->rtn = get_u8(v, "rtn");
    char board[2];
    pj_get_str(v, "board", board, sizeof board);
    b->board = board[0];
    b->slot = get_u8(v, "slot");
    b->usb_channel = get_u8(v, "usb_channel");
    b->mix = pj_get_bool(v, "mix", false);
    b->mix_with = get_u8(v, "mix_with");
    b->encrypted = pj_get_bool(v, "encrypted", false);
    b->broadcast_id = get_u32(v, "broadcast_id");
    b->stereo = pj_get_bool(v, "stereo", false);
    b->role = (uint8_t)name_to_int(v, "role", hub_api_role_name, SHOW_ROLE_UNKNOWN);
}

static void read_phone(const pj_t *v, show_phone_stream_t *ph)
{
    ph->enabled = pj_get_bool(v, "enabled", false);
    pj_get_str(v, "name", ph->name, sizeof ph->name);
    pj_get_str(v, "lang", ph->lang, sizeof ph->lang);
    pj_get_str(v, "program_info", ph->program_info, sizeof ph->program_info);
    ph->usb_channel = get_u8(v, "usb_channel");
    ph->mix = pj_get_bool(v, "mix", false);
    ph->mix_with = get_u8(v, "mix_with");
    ph->stereo = pj_get_bool(v, "stereo", false);
    ph->role = (uint8_t)name_to_int(v, "role", hub_api_role_name, SHOW_ROLE_UNKNOWN);
}

static void read_profile(const pj_t *v, show_profile_t *p)
{
    pj_t a, e, mc;
    pj_get_str(v, "name", p->name, sizeof p->name);
    p->extra_delay_ms = get_u16(v, "extra_delay_ms");
    p->tx_power_dbm = get_i8(v, "tx_power_dbm", 0);
    pj_get(v, "mode", &e);
    p->mode = pj_str_is(&e, "show") ? SHOW_MODE_SHOW : SHOW_MODE_NORMAL;
    p->input_channels = get_u8(v, "input_channels");
    pj_get(v, "broadcasts", &a);
    for (size_t i = 0; i < SHOW_MAX_BROADCASTS && get_at(&a, i, &e); i++) {
        read_bcast(&e, &p->bcast[i]);
    }
    pj_get(v, "phone_streams", &a);
    for (size_t i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL && get_at(&a, i, &e); i++) {
        read_phone(&e, &p->phone[i]);
    }
    pj_get(v, "multicast", &mc);
    p->mcast.enabled = pj_get_bool(&mc, "enabled", false);
    p->mcast.sap = pj_get_bool(&mc, "sap", false);
    p->mcast.double_send = pj_get_bool(&mc, "double_send", false);
    pj_get(&mc, "groups", &a);
    for (size_t i = 0; i < SHOW_MAX_MCAST_GROUPS && get_at(&a, i, &e); i++) {
        get_group(&e, &p->mcast.group[i]);
    }
    pj_get(&mc, "phone_groups", &a);
    for (size_t i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL && get_at(&a, i, &e); i++) {
        get_group(&e, &p->phone[i].group);
    }
    p->mcast_hub_encode_max = get_u8(&mc, "hub_encode_max");
    p->mcast_quality_kbps = get_u8(&mc, "quality"); /* "auto": 0, or "64", "96", "128" */
    p->presentation_ms = get_u16(v, "presentation_ms");
    pj_get_str(v, "ui_lang", p->ui_lang, sizeof p->ui_lang);
    pj_get_str(v, "original_lang", p->original_lang, sizeof p->original_lang);
    pj_get(v, "auracast_layout", &e); /* to land at the end of status.profile: A until then */
    p->auracast_layout = pj_str_is(&e, "S") ? SHOW_AURACAST_LAYOUT_S : SHOW_AURACAST_LAYOUT_A;
}

/* ---- USB and the meters ---- */

static void floors(float *f, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        f[i] = FLOOR_DB;
    }
}

static void audio_defaults(audio_hub_stats_t *as)
{
    floors(as->peak_dbfs, ROUTER_MAX_IN_CH);
    floors(as->hold_dbfs, ROUTER_MAX_IN_CH);
    floors(as->rms_dbfs, ROUTER_MAX_IN_CH);
    floors(&as->out_peak_dbfs[0][0], ROUTER_OUTPUTS);
    floors(&as->out_hold_dbfs[0][0], ROUTER_OUTPUTS);
    floors(&as->out_rms_dbfs[0][0], ROUTER_OUTPUTS);
    floors(as->phone_peak_dbfs, ROUTER_PHONE_FEEDS);
    floors(as->phone_hold_dbfs, ROUTER_PHONE_FEEDS);
    floors(as->phone_rms_dbfs, ROUTER_PHONE_FEEDS);
    floors(as->in16_peak_dbfs, ROUTER_MAX_IN_CH_ALL);
    floors(as->in16_hold_dbfs, ROUTER_MAX_IN_CH_ALL);
    floors(as->in16_rms_dbfs, ROUTER_MAX_IN_CH_ALL);
    floors(as->phone12_peak_dbfs, ROUTER_PHONE_FEEDS_ALL);
    floors(as->phone12_hold_dbfs, ROUTER_PHONE_FEEDS_ALL);
    floors(as->phone12_rms_dbfs, ROUTER_PHONE_FEEDS_ALL);
}

static void read_usb(const pj_t *root, panel_status_t *s)
{
    audio_hub_stats_t *as = &s->audio;
    pj_t usb, v, inputs, e;
    if (!pj_get(root, "usb", &usb) || !pj_is_obj(&usb)) {
        return;
    }
    s->usb_known = true;
    s->usb.mounted = pj_get_bool(&usb, "mounted", false);
    s->usb_channels = get_u8(&usb, "channels");
    pj_get_str(&usb, "card", s->usb_card, sizeof s->usb_card);
    pj_get_str(&usb, "port", s->usb_port, sizeof s->usb_port);
    s->usb_card_decided = pj_get_bool(&usb, "card_decided", true);

    pj_get(&usb, "state", &v);
    as->state = pj_str_is(&v, "streaming")   ? HUB_IN_RUN
                : pj_str_is(&v, "buffering") ? HUB_IN_PREFILL
                                             : HUB_IN_IDLE;
    s->usb.streaming = as->state != HUB_IN_IDLE;
    as->fifo_us = round_u32(pj_get_num(&usb, "fifo_ms", 0.0) * 1000.0);
    as->fb_millihz = round_i32(pj_get_num(&usb, "feedback_hz", 0.0) * 1000.0);
    s->usb.fb_millihz = (uint32_t)as->fb_millihz;
    as->underruns = get_u32(&usb, "underruns");

    pj_get(&usb, "inputs", &inputs);
    size_t n = 0;
    for (; n < ROUTER_MAX_IN_CH_ALL && get_at(&inputs, n, &e); n++) {
        as->in16_rms_dbfs[n] = get_db(&e, "rms_dbfs");
        as->in16_peak_dbfs[n] = get_db(&e, "peak_dbfs");
        as->in16_hold_dbfs[n] = get_db(&e, "hold_dbfs");
        as->in16_clips[n] = get_u32(&e, "clips");
        as->in16_clipping[n] = pj_get_bool(&e, "clipping", false);
        as->in16_silent[n] = pj_get_bool(&e, "silent", false);
        if (n < ROUTER_MAX_IN_CH) { /* the same meters for the code written before the 16-channel card */
            as->rms_dbfs[n] = as->in16_rms_dbfs[n];
            as->peak_dbfs[n] = as->in16_peak_dbfs[n];
            as->hold_dbfs[n] = as->in16_hold_dbfs[n];
            as->clips[n] = as->in16_clips[n];
            as->clipping[n] = as->in16_clipping[n];
            as->silent[n] = as->in16_silent[n];
        }
    }
    as->in_channels = (uint8_t)n;
}

/* A broadcast's output meters, at its board and slot (what the hub calls out_*[bus][side]; slots 2 and 3 of a TDM bus
 * have no such entry there either). */
static void read_output(const pj_t *b, const show_broadcast_t *pb, audio_hub_stats_t *as)
{
    const int bus = pb->board - 'A', side = pb->slot;
    if (!pb->enabled || bus < 0 || bus >= ROUTER_BUSES || side < 0 || side >= ROUTER_SIDES) {
        return;
    }
    as->out_rms_dbfs[bus][side] = get_db(b, "rms_dbfs");
    as->out_peak_dbfs[bus][side] = get_db(b, "peak_dbfs");
    as->out_hold_dbfs[bus][side] = get_db(b, "hold_dbfs");
    as->out_clips[bus][side] = get_u32(b, "clips");
    as->out_clipping[bus][side] = pj_get_bool(b, "clipping", false);
    as->out_silent[bus][side] = pj_get_bool(b, "silent", false);
}

/* The API has no phone-feed meters yet (the map's gap): a feed plays the USB channels of its profile route, so their
 * meters stand in, the louder of a mix's two. */
static void phone_feeds(panel_status_t *s)
{
    audio_hub_stats_t *as = &s->audio;
    const int channels = as->in_channels;
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL; i++) {
        const show_phone_stream_t *ph = &s->profile.phone[i];
        if (!ph->enabled) {
            continue;
        }
        const int ch = ph->usb_channel, ch2 = ph->mix ? ph->mix_with : -1;
        float rms = FLOOR_DB, peak = FLOOR_DB, hold = FLOOR_DB;
        bool clipping = false, silent = true;
        for (int k = 0; k < 2; k++) {
            const int c = k == 0 ? ch : ch2;
            if (c < 0 || c >= channels) {
                continue;
            }
            rms = as->in16_rms_dbfs[c] > rms ? as->in16_rms_dbfs[c] : rms;
            peak = as->in16_peak_dbfs[c] > peak ? as->in16_peak_dbfs[c] : peak;
            hold = as->in16_hold_dbfs[c] > hold ? as->in16_hold_dbfs[c] : hold;
            clipping |= as->in16_clipping[c];
            silent &= as->in16_silent[c];
        }
        as->phone12_on[i] = true;
        as->phone12_rms_dbfs[i] = rms;
        as->phone12_peak_dbfs[i] = peak;
        as->phone12_hold_dbfs[i] = hold;
        as->phone12_clipping[i] = clipping;
        as->phone12_silent[i] = silent;
        if (i < ROUTER_PHONE_FEEDS) {
            as->phone_on[i] = true;
            as->phone_rms_dbfs[i] = rms;
            as->phone_peak_dbfs[i] = peak;
            as->phone_hold_dbfs[i] = hold;
            as->phone_clipping[i] = clipping;
            as->phone_silent[i] = silent;
        }
    }
    as->phone_feeds = SHOW_MAX_PHONE_STREAMS_ALL;
}

/* ---- each broadcast's live part ---- */

static void read_finding(const pj_t *b, hub_ui_finding_t *f)
{
    pj_t v, sug;
    if (!pj_get(b, "finding", &v) || !pj_is_obj(&v) || pj_get_bool(&v, "dismissed", false)) {
        return; /* as hub_app's adapter: a dismissed one is not shown */
    }
    f->active = true;
    pj_get_str(&v, "kind", f->kind, sizeof f->kind);
    pj_get_str(&v, "text", f->text, sizeof f->text);
    if (pj_get(&v, "suggest", &sug) && pj_is_obj(&sug)) {
        f->sug_ch = get_i8(&sug, "ch", -1);
        f->sug_ch2 = get_i8(&sug, "ch2", -1);
    }
}

static void read_broadcasts(const pj_t *root, panel_status_t *s)
{
    pj_t a, e, route;
    pj_get(root, "broadcasts", &a);
    for (size_t i = 0; i < SHOW_MAX_BROADCASTS && get_at(&a, i, &e); i++) {
        if (pj_get(&e, "route", &route)) {
            s->route_ch[i] = get_i8(&route, "ch", -1);
            s->route_ch2[i] = get_i8(&route, "ch2", -1);
        }
        read_output(&e, &s->profile.bcast[i], &s->audio);
        read_finding(&e, &s->finding[i]);
    }
}

/* ---- the transmitters ---- */

static void read_s31_info(const pj_t *v, link_hello_ack_t *h, int board)
{
    pj_t role;
    char s[24];
    unsigned major = 0, minor = 0, b[6];
    h->proto_ver = LINK_PROTO_VERSION;
    pj_get_str(v, "fw", h->fw_version, sizeof h->fw_version);
    pj_get(v, "role", &role);
    h->board_role = pj_str_is(&role, "A") ? LINK_ROLE_A : pj_str_is(&role, "B") ? LINK_ROLE_B : (board == 0 ? LINK_ROLE_A : LINK_ROLE_B);
    pj_get_str(v, "chip", s, sizeof s);
    if (sscanf(s, "v%u.%u", &major, &minor) == 2) {
        h->chip_rev_major = (uint8_t)major;
        h->chip_rev_minor = (uint8_t)minor;
    }
    pj_get_str(v, "bt_addr", s, sizeof s);
    if (sscanf(s, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6) {
        for (int k = 0; k < 6; k++) {
            h->bd_addr[k] = (uint8_t)b[k];
        }
    }
}

static void read_s31_map(const pj_t *st, link_status_t *out)
{
    pj_t v;
    char hex[HUB_API_CHAN_MAP_HEX];
    if (!pj_get(st, "chan_map", &v) || !pj_is_obj(&v)) {
        return;
    }
    pj_get_str(&v, "map", hex, sizeof hex);
    if (strlen(hex) == 2u * LINK_CHAN_MAP_LEN) {
        for (size_t k = 0; k < LINK_CHAN_MAP_LEN; k++) {
            const int hi = hex_digit(hex[2 * k]), lo = hex_digit(hex[2 * k + 1]);
            out->chan_map[k] = hi >= 0 && lo >= 0 ? (uint8_t)(hi << 4 | lo) : 0;
        }
    }
    out->chan_map_flags = pj_get_bool(&v, "pending", false) ? LINK_CHAN_MAP_PENDING : 0;
    out->chan_map_hci = get_u8(&v, "hci");
}

static void read_s31_status(const pj_t *v, link_status_t *st)
{
    pj_t a, e;
    st->input_state = (uint8_t)name_to_int(v, "input", tx_input_name, LINK_IN_NO_CLOCK);
    st->ring_level_us = round_u32(pj_get_num(v, "ring_ms", 0.0) * 1000.0);
    st->drift_mppm = round_i32(pj_get_num(v, "drift_ppm", 0.0) * 1000.0);
    st->slips = get_u32(v, "slips");
    st->inserts = get_u32(v, "inserts");
    st->resets = get_u16(v, "resets");
    st->i2s_overruns = get_u32(v, "i2s_overruns");
    st->cpu_enc_pct = get_u8(v, "cpu_enc_pct");
    st->cpu_other_pct = get_u8(v, "cpu_other_pct");
    st->heap_internal_free = get_u32(v, "heap_free");
    st->tx_power_dbm = get_i8(v, "tx_power_dbm", 0);
    pj_get(v, "slots", &a);
    size_t n = 0;
    for (; n < LINK_MAX_SLOTS && get_at(&a, n, &e); n++) {
        st->slot[n].state = (uint8_t)name_to_int(&e, "state", slot_state_name, LINK_SLOT_IDLE);
        st->slot[n].sdu_sent = get_u32(&e, "sent");
        st->slot[n].sdu_late = get_u32(&e, "late");
    }
    st->slot_count = (uint8_t)n;
    read_s31_map(v, st);
    st->level_window_ms = get_u16(v, "level_window_ms");
    pj_get(v, "health", &a);
    n = 0;
    for (; n < LINK_MAX_HEALTH && get_at(&a, n, &e); n++) {
        link_slot_health_t *h = &st->health[n];
        pj_t src;
        h->source = pj_get(&e, "source", &src) && !pj_is_null(&src) ? get_u8(&e, "source") : LINK_HEALTH_SOURCE_NONE;
        h->input_state = (uint8_t)name_to_int(&e, "input", tx_input_name, LINK_IN_NO_CLOCK);
        h->rms_dbfs_x10 = (int16_t)round_i32(pj_get_num(&e, "rms_dbfs", -120.0) * 10.0);
        h->peak_dbfs_x10 = (int16_t)round_i32(pj_get_num(&e, "peak_dbfs", -120.0) * 10.0);
        h->flags = (uint8_t)((pj_get_bool(&e, "silent", false) ? LINK_HEALTH_SILENT : 0u) |
                             (pj_get_bool(&e, "digital_zero", false) ? LINK_HEALTH_DIGITAL_ZERO : 0u) |
                             (pj_get_bool(&e, "clipping", false) ? LINK_HEALTH_CLIPPED : 0u) |
                             (pj_get_bool(&e, "not_fed", false) ? LINK_HEALTH_NOT_FED : 0u));
        h->clips = get_u32(&e, "clips");
    }
    st->health_count = (uint8_t)n;
}

static void read_transmitters(const pj_t *root, panel_status_t *s)
{
    pj_t a, e, v;
    pj_get(root, "transmitters", &a);
    for (int i = 0; i < HUB_LINKS && get_at(&a, (size_t)i, &e); i++) {
        hub_s31_info_t *t = &s->s31[i];
        t->state = (hub_s31_state_t)name_to_int(&e, "state", s31_state_name, HUB_S31_OFFLINE);
        t->link_up = pj_get_bool(&e, "link_up", false);
        t->version_mismatch = pj_get_bool(&e, "version_mismatch", false);
        t->link_downs = get_u32(&e, "link_downs");
        t->retransmits = get_u32(&e, "retransmits");
        t->config_rejects = get_u32(&e, "rejected");
        pj_get_str(&e, "last_event", t->last_event, sizeof t->last_event);
        if (pj_get(&e, "info", &v) && pj_is_obj(&v)) {
            t->have_info = true;
            read_s31_info(&v, &t->info, i);
        }
        if (pj_get(&e, "status", &v) && pj_is_obj(&v)) {
            t->have_status = true;
            t->status_age_ms = get_u32(&v, "age_ms");
            read_s31_status(&v, &t->status);
        }
    }
}

/* ---- the phone streams ---- */

/* One stream's status.multicast entry into the plan and the counters; k: 0..15, the hub's stream k + 1. */
static void read_stream(const pj_t *e, int k, panel_status_t *s)
{
    hub_api_stream_src_t *src = &s->plan.src[k];
    net_mcast_stats_t *n = &s->net;
    src->source = (uint8_t)name_to_int(e, "source", hub_api_stream_source_name, HUB_API_SOURCE_OFF);
    src->health = (uint8_t)name_to_int(e, "health", hub_api_stream_health_name, HUB_API_HEALTH_OK);
    n->packets_all[k] = get_u32(e, "packets");
    n->send_errors_all[k] = get_u32(e, "errors");
    if (k < SHOW_MAX_BROADCASTS) {
        n->packets_sent[k] = n->packets_all[k];
        n->send_errors[k] = n->send_errors_all[k];
    }
    if (src->source == HUB_API_SOURCE_ENCODER) {
        n->encoder_all |= (uint16_t)(1u << k);
    }
    n->channels_all[k] = get_u8(e, "channels");
}

static void read_multicast(const pj_t *root, panel_status_t *s)
{
    net_mcast_stats_t *n = &s->net;
    pj_t mc, a, e, v;
    char ip[24];
    uint8_t b[4];
    if (!pj_get(root, "multicast", &mc) || !pj_is_obj(&mc)) {
        return;
    }
    n->link_up = pj_get_bool(&mc, "eth_up", false);
    n->running = pj_get_bool(&mc, "running", false);
    pj_get_str(&mc, "ip", ip, sizeof ip);
    n->ip_ok = parse_addr(ip, b, NULL);
    if (n->ip_ok) {
        n->ip_addr = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]; /* host order */
    }
    n->dropped_blocks = get_u32(&mc, "dropped_blocks");

    uint8_t known = 0;
    pj_get(&mc, "streams", &a);
    for (int i = 0; i < SHOW_MAX_BROADCASTS && get_at(&a, (size_t)i, &e); i++) {
        read_stream(&e, i, s);
        n->streams += pj_get_bool(&e, "enabled", false) ? 1 : 0;
        known = (uint8_t)(i + 1);
    }
    pj_get(&mc, "phone_streams", &a);
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL && get_at(&a, (size_t)i, &e); i++) {
        const int k = SHOW_MAX_BROADCASTS + i;
        read_stream(&e, k, s);
        s->phones[i].packets = n->packets_all[k];
        s->phones[i].errors = n->send_errors_all[k];
        if (i < SHOW_MAX_PHONE_STREAMS) {
            n->phone_packets_sent[i] = n->packets_all[k];
            n->phone_send_errors[i] = n->send_errors_all[k];
        }
        known = (uint8_t)(k + 1);
    }
    s->plan.known = known;

    if (pj_get(&mc, "laptop", &v) && pj_is_obj(&v)) {
        hub_api_laptop_t *l = &s->plan.laptop;
        l->on = pj_get_bool(&v, "on", false);
        l->present = pj_get_bool(&v, "present", false);
        l->placed = pj_get_bool(&v, "placed", false);
        l->hub_overload = pj_get_bool(&v, "hub_overload", false);
        l->hub_encode_max = get_u8(&v, "hub_encode_max");
        l->capacity = get_u8(&v, "capacity");
        l->handoffs = get_u32(&v, "handoffs");
        pj_iter_t it;
        pj_get(&v, "quiet_streams", &a);
        pj_iter(&a, &it);
        while (pj_next(&it, &e)) {
            double stream;
            if (pj_num(&e, &stream) && stream >= 1.0 && stream <= 32.0) {
                l->quiet_streams |= 1u << ((unsigned)stream - 1u);
            }
        }
    }
    if (pj_get(&mc, "encoder", &v) && pj_is_obj(&v)) {
        const int state = name_to_int(&v, "state", hub_api_encoder_state_name, HUB_API_ENCODER_ABSENT);
        n->encoder_registered = state != HUB_API_ENCODER_ABSENT;
        n->encoder_up = state == HUB_API_ENCODER_UP;
        n->encoder_adopted = state == HUB_API_ENCODER_UP;
        n->encoder_channels = get_u8(&v, "channels");
        n->encoder_kbps = get_u16(&v, "kbps");
        n->encoder_load_permille = get_u16(&v, "load_permille");
        n->encoder_losses = get_u32(&v, "losses");
    }
}

static void read_phone_streams(const pj_t *root, panel_status_t *s)
{
    pj_t a, e;
    pj_get(root, "phone_streams", &a);
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL && get_at(&a, (size_t)i, &e); i++) {
        s->phones[i].air = (hub_api_phone_air_t)name_to_int(&e, "air", phone_air_name, HUB_API_PHONE_OFF);
        s->phones[i].copies = get_u32(&e, "copies");
    }
    s->phones_in_use = hub_api_phone_streams_in_use(&s->profile);
}

static void read_direct(const pj_t *root, panel_status_t *s)
{
    net_mcast_stats_t *n = &s->net;
    pj_t d, a, e;
    if (!pj_get(root, "direct", &d) || !pj_is_obj(&d)) {
        return;
    }
    n->direct_on = pj_get_bool(&d, "on", false);
    n->direct_port = get_u16(&d, "port");
    n->direct_copies = get_u16(&d, "copies");
    n->direct_peak = get_u16(&d, "peak");
    n->direct_max = get_u16(&d, "cap");
    n->direct_accepted = get_u32(&d, "accepted");
    n->direct_refused = get_u32(&d, "refused");
    n->direct_refused_full = get_u32(&d, "refused_full");
    n->direct_expired = get_u32(&d, "expired");
    n->direct_send_errors = get_u32(&d, "send_errors");
    double v;
    pj_get(&d, "per_broadcast", &a);
    for (int i = 0; i < SHOW_MAX_BROADCASTS && get_at(&a, (size_t)i, &e); i++) {
        if (pj_num(&e, &v)) {
            n->direct_per_stream[i] = (uint16_t)round_u32(v);
            n->direct_all[i] = n->direct_per_stream[i];
        }
    }
    pj_get(&d, "per_phone_stream", &a);
    for (int i = 0; i < SHOW_MAX_PHONE_STREAMS_ALL && get_at(&a, (size_t)i, &e); i++) {
        if (pj_num(&e, &v)) {
            n->direct_all[SHOW_MAX_BROADCASTS + i] = (uint16_t)round_u32(v);
            if (i < SHOW_MAX_PHONE_STREAMS) {
                n->phone_direct_per_stream[i] = n->direct_all[SHOW_MAX_BROADCASTS + i];
            }
        }
    }
}

static void read_plan(const pj_t *root, panel_status_t *s)
{
    pj_t v;
    if (!pj_get(root, "plan", &v) || !pj_is_obj(&v)) {
        return;
    }
    hub_api_plan_t *p = &s->plan.plan;
    p->streams = get_u8(&v, "streams");
    p->planned = get_u8(&v, "planned");
    p->hub_encoded = get_u8(&v, "hub_encoded");
    p->laptop_encoded = get_u8(&v, "laptop_encoded");
    p->quiet = get_u8(&v, "quiet");
    p->bitrate_kbps = get_u16(&v, "bitrate_kbps");
    p->complexity = get_u8(&v, "complexity");
    p->quality_kbps = get_u16(&v, "quality"); /* "auto": 0 */
    p->reason = (uint8_t)name_to_int(&v, "reason", hub_api_plan_reason_name, HUB_API_PLAN_BUILD);
    p->laptop = (uint8_t)name_to_int(&v, "laptop", hub_api_laptop_state_name, HUB_API_LAPTOP_OFF);
    hub_api_plan_card_t *c = &s->plan.card;
    c->card_encoded = get_u8(&v, "card_encoded");
    c->card_kbps = get_u16(&v, "card_kbps");
    c->air_rate_mbps = get_u8(&v, "air_rate_mbps");
    c->air_permille = get_u16(&v, "air_permille");
    c->air_over = pj_get_bool(&v, "air_over", false);
    c->air_since_ms = get_u32(&v, "air_since_ms");
}

/* ---- the small objects ---- */

static void read_pending(const pj_t *root, hub_ui_pending_t *out)
{
    pj_t v;
    if (!pj_get(root, "pending", &v) || !pj_is_obj(&v)) {
        return;
    }
    out->id = get_u32(&v, "id");
    out->expires_ms = get_u32(&v, "expires_ms");
    pj_get_str(&v, "what", out->what, sizeof out->what);
    pj_get_str(&v, "origin", out->who, sizeof out->who);
}

static void read_monitor(const pj_t *root, hub_ui_monitor_t *m)
{
    pj_t v;
    if (!pj_get(root, "monitor", &v) || !pj_is_obj(&v)) {
        return;
    }
    m->ready = pj_get_bool(&v, "ready", false);
    m->channel = get_i8(&v, "channel", -1);
    const int bc = (int)pj_get_int(&v, "broadcast", 0); /* 1..4, 0 = none */
    m->broadcast = (int8_t)(bc >= 1 && bc <= SHOW_MAX_BROADCASTS ? bc - 1 : -1);
    m->no_source = pj_get_bool(&v, "no_source", false);
    m->volume = get_u8(&v, "volume");
}

static void read_path(const pj_t *pres, const char *key, hub_api_path_t *p)
{
    pj_t v;
    if (!pj_get(pres, key, &v) || !pj_is_obj(&v)) {
        return;
    }
    p->latency_us = get_u32(&v, "latency_us");
    p->source = (hub_api_path_source_t)name_to_int(&v, "source", path_source_name, HUB_API_PATH_ESTIMATE);
    p->stored = pj_get_bool(&v, "stored", false);
    p->delay_us = get_u32(&v, "delay_us");
    p->late_us = get_u32(&v, "late_us");
}

static void read_presentation(const pj_t *root, hub_api_presentation_t *p)
{
    pj_t v, x;
    if (!pj_get(root, "presentation", &v) || !pj_is_obj(&v)) {
        return;
    }
    p->presentation_ms = get_u16(&v, "presentation_ms");
    p->announced_ms = get_u16(&v, "announced_ms");
    p->paths = pj_get(&v, "auracast", &x) && pj_is_obj(&x);
    read_path(&v, "auracast", &p->auracast);
    read_path(&v, "local", &p->local);
    p->changing = pj_get_bool(&v, "changing", false);
}

static void read_now_playing(const pj_t *root, panel_status_t *s)
{
    pj_t v, x;
    if (!pj_get(root, "now_playing", &v) || !pj_is_obj(&v)) {
        return;
    }
    hub_api_np_view_t *np = &s->np;
    hub_api_np_report_t *r = &np->r;
    s->have_np = true;
    pj_get_str(&v, "origin", np->origin, sizeof np->origin);
    pj_get_str(&v, "other_origin", np->other_origin, sizeof np->other_origin);
    np->age_ms = get_u32(&v, "age_ms");
    np->stale = pj_get_bool(&v, "stale", false);
    pj_get_str(&v, "show", r->show, sizeof r->show);
    if (pj_get(&v, "item", &x) && pj_is_obj(&x)) {
        pj_get_str(&x, "id", r->item_id, sizeof r->item_id);
        pj_get_str(&x, "title", r->title, sizeof r->title);
        r->item = get_u16(&x, "number");
        r->items = get_u16(&x, "count");
    }
    r->state = (uint8_t)name_to_int(&v, "state", hub_api_np_state_name, HUB_API_NP_OFF);
    r->running = pj_get_bool(&v, "running", false);
    r->position_ms = get_u32(&v, "position_ms");
    r->duration_ms = get_u32(&v, "duration_ms");
    r->out_ms = get_u32(&v, "out_ms");
    if (pj_get(&v, "remaining_ms", &x) && !pj_is_null(&x)) {
        np->remaining_known = true;
        np->remaining_ms = get_u32(&v, "remaining_ms");
    }
    r->fps_milli = round_u32(pj_get_num(&v, "fps", 0.0) * 1000.0);
    r->countdown_ms = (int32_t)pj_get_int(&v, "countdown_ms", 0);
    if (pj_get(&v, "next", &x) && pj_is_obj(&x)) {
        pj_get_str(&x, "title", r->next_title, sizeof r->next_title);
        pj_get_str(&x, "at", r->next_at, sizeof r->next_at);
    }
    pj_get_str(&v, "alarm", r->alarm, sizeof r->alarm);
    pj_get_str(&v, "clock", r->clock, sizeof r->clock);
    np->reports = get_u32(&v, "reports");
}

static void read_captions(const pj_t *root, hub_ui_captions_t *cc)
{
    pj_t v, a, e;
    if (!pj_get(root, "captions", &v) || !pj_is_obj(&v)) {
        return;
    }
    cc->on_air = pj_get_bool(&v, "on_air", false);
    pj_get(&v, "sessions", &a);
    pj_iter_t it;
    pj_iter(&a, &it);
    while (pj_next(&it, &e)) {
        const int64_t n = pj_get_int(&e, "session", 0); /* 1..8 */
        if (n < 1 || n > HUB_API_CC_SESSIONS) {
            continue;
        }
        hub_ui_caption_session_t *x = &cc->session[n - 1];
        x->used = true;
        x->kind = (uint8_t)name_to_int(&e, "kind", hub_api_cc_kind_name, 0);
        pj_get_str(&e, "lang", x->lang, sizeof x->lang);
        pj_get_str(&e, "label", x->label, sizeof x->label);
        x->air = (uint8_t)name_to_int(&e, "air", hub_api_cc_air_name, 0);
        x->plays = pj_get_bool(&e, "plays", false);
    }
}

static void read_net_plan(const pj_t *v, hub_api_net_plan_t *p)
{
    p->mode = (uint8_t)name_to_int(v, "mode", net_mode_name, HUB_API_NET_OFF);
    p->ip = get_ip_net(v, "address");
    p->netmask = get_ip_net(v, "netmask");
    p->gw = get_ip_net(v, "gateway");
    p->dhcp_wait_s = get_u8(v, "dhcp_wait");
}

static void read_network(const pj_t *root, hub_api_net_t *n)
{
    pj_t v, x;
    if (!pj_get(root, "network", &v) || !pj_is_obj(&v)) {
        return;
    }
    n->now.mode = (uint8_t)name_to_int(&v, "mode", net_mode_name, HUB_API_NET_OFF);
    n->now.dhcp_wait_s = get_u8(&v, "dhcp_wait");
    n->link_up = pj_get_bool(&v, "link_up", false);
    n->ip = get_ip_net(&v, "address");
    n->netmask = get_ip_net(&v, "netmask");
    n->gw = get_ip_net(&v, "gateway");
    n->from = (uint8_t)name_to_int(&v, "from", net_from_name, HUB_API_NET_FROM_NONE);
    n->since_ms = get_u32(&v, "since_ms");
    if (pj_get(&v, "next_start", &x) && pj_is_obj(&x)) {
        n->has_next = true;
        read_net_plan(&x, &n->next);
    }
}

/* status.network.querier (contract p4-ctl-panel, 2026-11-03): its text is get_querier_line's; "" from a hub of before. */
static void read_querier(const pj_t *root, panel_status_t *s)
{
    pj_t v, q;
    if (pj_get(root, "network", &v) && pj_get(&v, "querier", &q) && pj_is_obj(&q)) {
        pj_get_str(&q, "text", s->querier_line, sizeof s->querier_line);
    }
}

static void read_listeners(const pj_t *root, hub_api_lsn_summary_t *l)
{
    pj_t v;
    if (!pj_get(root, "listeners", &v) || !pj_is_obj(&v)) {
        return;
    }
    l->on = pj_get_bool(&v, "on", false);
    l->totals.phones = get_u16(&v, "phones");
    l->totals.direct = get_u16(&v, "direct");
    l->totals.multicast = get_u16(&v, "multicast");
    l->totals.silent = get_u16(&v, "silent");
    pj_get_str(&v, "text", l->text, sizeof l->text);
}

static void read_line_out(const pj_t *root, audio_hub_line_out_t *l)
{
    pj_t v;
    if (!pj_get(root, "line_out", &v) || !pj_is_obj(&v)) {
        return;
    }
    pj_t st;
    pj_get(&v, "state", &st);
    /* hub_api_line_state_t and audio_hub_line_state_t have the same numbers and these words */
    l->state = pj_str_is(&st, "on")      ? AUDIO_HUB_LINE_ON
               : pj_str_is(&st, "off")   ? AUDIO_HUB_LINE_OFF
               : pj_str_is(&st, "error") ? AUDIO_HUB_LINE_ERROR
                                         : AUDIO_HUB_LINE_ABSENT;
    l->stream = get_u8(&v, "stream");
    l->channel = (int8_t)(l->stream > 0 ? l->stream - 1 : -1);
    l->stereo = !pj_get_bool(&v, "mono", true);
    l->level_db = get_i8(&v, "level_db", 0);
    l->muted = pj_get_bool(&v, "muted", false);
}

/* ---- the answers ---- */

/* The answer inside the cable's envelope, or as it is. */
static panel_answer_t open_answer(const char *json, size_t len, pj_t *body)
{
    pj_t root, st, inner;
    if (!pj_doc(json, len, &root)) {
        return PANEL_ANSWER_BAD_JSON;
    }
    if (pj_get(&root, "status", &st) && pj_get(&root, "body", &inner)) {
        double code;
        if (!pj_num(&st, &code) || (int)code != 200) {
            return PANEL_ANSWER_REFUSED;
        }
        root = inner;
    }
    if (!pj_is_obj(&root)) {
        return PANEL_ANSWER_WRONG;
    }
    *body = root;
    return PANEL_ANSWER_OK;
}

static void status_defaults(panel_status_t *s)
{
    memset(s, 0, sizeof *s);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        s->route_ch[i] = s->route_ch2[i] = -1;
        s->finding[i].sug_ch = s->finding[i].sug_ch2 = -1;
    }
    s->monitor.channel = s->monitor.broadcast = -1;
    audio_defaults(&s->audio);
    s->usb_card_decided = true;
    s->line_out.channel = -1;
}

void panel_model_init(panel_copy_t *c)
{
    memset(c, 0, sizeof *c);
    status_defaults(&c->s);
    c->i.usb_card_decided = true;
    c->i.direct.max_copies = 250; /* never 0 (hub_ui_direct_setting_t); the writer's default */
    c->i.direct.frames = 1;
    c->l.on = false;
}

panel_answer_t panel_model_status(panel_copy_t *c, const char *json, size_t len, uint64_t now_ms)
{
    pj_t root, v;
    const panel_answer_t res = open_answer(json, len, &root);
    if (res != PANEL_ANSWER_OK) {
        return res;
    }
    if (!pj_get(&root, "uptime_ms", &v) && !pj_get(&root, "usb", &v)) {
        return PANEL_ANSWER_WRONG; /* an error's body, or another answer */
    }
    panel_status_t *s = &c->s;
    status_defaults(s);
    s->taken_ms = now_ms;
    s->uptime_ms = (uint64_t)pj_get_num(&root, "uptime_ms", 0.0);
    s->on_air = pj_get_bool(&root, "on_air", false);
    if (pj_get(&root, "tools", &v)) {
        s->routing_test = pj_get_bool(&v, "routing_test", false);
    }
    if (pj_get(&root, "profile", &v) && pj_is_obj(&v)) {
        read_profile(&v, &s->profile);
    }
    pj_get_str(&root, "profile_source", s->profile_source, sizeof s->profile_source);
    read_usb(&root, s);
    read_broadcasts(&root, s);
    phone_feeds(s);
    read_transmitters(&root, s);
    read_multicast(&root, s);
    read_phone_streams(&root, s);
    read_direct(&root, s);
    read_plan(&root, s);
    read_pending(&root, &s->pending);
    read_monitor(&root, &s->monitor);
    read_presentation(&root, &s->presentation);
    read_now_playing(&root, s);
    read_captions(&root, &s->captions);
    read_network(&root, &s->network);
    read_querier(&root, s);
    read_listeners(&root, &s->listeners);
    read_line_out(&root, &s->line_out);
    if (pj_get(&root, "microsd", &v)) {
        s->card.mounted = pj_get_bool(&v, "mounted", false);
        s->card.read_only = pj_get_bool(&v, "read_only", false);
    }
    c->have_status = true;
    return PANEL_ANSWER_OK;
}

static void read_direct_setting(const pj_t *root, hub_ui_direct_setting_t *d)
{
    pj_t v, x, name;
    if (!pj_get(root, "direct", &v) || !pj_is_obj(&v)) {
        return;
    }
    d->on = pj_get_bool(&v, "on", false);
    d->max_copies = get_u16(&v, "max_copies");
    d->frames = get_u8(&v, "frames");
    pj_get(&v, "source", &x);
    for (int k = 0; k < HUB_UI_DIRECT_KEYS; k++) {
        pj_get(&x, hub_api_direct_key(k), &name);
        for (int n = 0; n < 3; n++) {
            if (pj_str_is(&name, hub_api_venue_source_name(n))) {
                d->src[k] = (uint8_t)n;
            }
        }
    }
    pj_get(&v, "line", &x);
    for (int k = 0; k < HUB_UI_DIRECT_KEYS; k++) {
        d->line[k] = (int)pj_get_int(&x, hub_api_direct_key(k), 0);
    }
}

panel_answer_t panel_model_info(panel_copy_t *c, const char *json, size_t len)
{
    pj_t root, v;
    const panel_answer_t res = open_answer(json, len, &root);
    if (res != PANEL_ANSWER_OK) {
        return res;
    }
    if (!pj_get(&root, "firmware", &v)) {
        return PANEL_ANSWER_WRONG;
    }
    panel_info_t *i = &c->i;
    memset(i, 0, sizeof *i);
    i->direct.max_copies = 250;
    i->direct.frames = 1;
    pj_get_str(&root, "firmware", i->firmware, sizeof i->firmware);
    pj_get_str(&root, "hub_id", i->hub_id, sizeof i->hub_id);
    read_direct_setting(&root, &i->direct);
    if (pj_get(&root, "captions", &v)) {
        i->captions_accepts = pj_get_bool(&v, "accepts", false);
    }
    if (pj_get(&root, "line_out", &v)) {
        i->line_present = pj_get_bool(&v, "present", false);
        pj_get_str(&v, "chip", i->line_chip, sizeof i->line_chip);
        i->line_outputs = get_u8(&v, "outputs");
    }
    i->usb_channels = get_u8(&root, "usb_channels");
    pj_get_str(&root, "usb_card", i->usb_card, sizeof i->usb_card);
    pj_get_str(&root, "usb_port", i->usb_port, sizeof i->usb_port);
    i->usb_card_decided = pj_get_bool(&root, "usb_card_decided", true);
    c->have_info = true;
    return PANEL_ANSWER_OK;
}

static void read_lsn_stream(const pj_t *e, hub_api_lsn_stream_t *st)
{
    pj_t v;
    st->shown = true;
    st->phones = get_u16(e, "phones");
    st->direct = get_u16(e, "direct");
    st->multicast = get_u16(e, "multicast");
    st->left = get_u16(e, "left");
    st->silent = get_u16(e, "silent");
    if (pj_get(e, "loss_pct", &v) && pj_is_obj(&v)) { /* percent with a decimal: per mille here */
        st->loss_median_pml = (uint16_t)round_u32(pj_get_num(&v, "median", 0.0) * 10.0);
        st->loss_p95_pml = (uint16_t)round_u32(pj_get_num(&v, "p95", 0.0) * 10.0);
    }
    if (pj_get(e, "behind_ms", &v) && pj_is_obj(&v)) {
        st->behind_median_ms = (int16_t)pj_get_int(&v, "median", 0);
        st->behind_p95_ms = (int16_t)pj_get_int(&v, "p95", 0);
    }
}

panel_answer_t panel_model_listeners(panel_copy_t *c, const char *json, size_t len)
{
    pj_t root, v, e;
    const panel_answer_t res = open_answer(json, len, &root);
    if (res != PANEL_ANSWER_OK) {
        return res;
    }
    if (!pj_get(&root, "on", &v)) {
        return PANEL_ANSWER_WRONG;
    }
    panel_lsn_t *l = &c->l;
    memset(l, 0, sizeof *l);
    l->on = pj_get_bool(&root, "on", false);
    if (pj_get(&root, "totals", &v)) {
        hub_api_lsn_totals_t *t = &l->view.totals;
        t->phones = get_u16(&v, "phones");
        t->direct = get_u16(&v, "direct");
        t->multicast = get_u16(&v, "multicast");
        t->left = get_u16(&v, "left");
        t->silent = get_u16(&v, "silent");
        t->known = get_u16(&v, "known");
        t->reports = get_u32(&v, "reports");
        t->rejected = get_u32(&v, "rejected");
        t->dropped = get_u32(&v, "dropped");
    }
    pj_get(&root, "streams", &v);
    pj_iter_t it;
    pj_iter(&v, &it);
    while (pj_next(&it, &e)) {
        const int64_t s = pj_get_int(&e, "stream", -1);
        if (s >= 0 && s < (int64_t)HUB_API_LSN_STREAMS) {
            read_lsn_stream(&e, &l->view.stream[s]);
        }
    }
    c->have_listeners = true;
    return PANEL_ANSWER_OK;
}

/* ---- what needs more than one answer, or the time ---- */

uint32_t panel_model_presentation_ms(const panel_copy_t *c)
{
    const uint32_t t = c->s.presentation.presentation_ms;
    return t > SHOW_PRESENTATION_MAX_MS ? SHOW_PRESENTATION_MAX_MS : t;
}

/* The film time the audience hears now: the player reports the sound leaving the laptop (its audio-pts), which the hall,
 * Auracast and the phones play T later. So the position is T behind (the remaining time T more), and an armed start
 * comes T later. With T off nothing moves. */
static void heard_now(const panel_copy_t *c, hub_api_np_view_t *out)
{
    const uint32_t t = panel_model_presentation_ms(c);
    if (t == 0) {
        return;
    }
    hub_api_np_report_t *r = &out->r;
    if (r->running) {
        r->position_ms = r->position_ms > t ? r->position_ms - t : 0u;
        const uint32_t end = r->out_ms != 0 ? r->out_ms : r->duration_ms;
        if (out->remaining_known && end != 0) {
            out->remaining_ms = end > r->position_ms ? end - r->position_ms : 0u;
        }
    }
    if (r->state == HUB_API_NP_ARMED) {
        r->countdown_ms += (int32_t)t;
    }
}

bool panel_model_now_playing(const panel_copy_t *c, uint64_t now_ms, hub_api_np_view_t *out)
{
    if (!c->s.have_np) {
        return false;
    }
    *out = c->s.np;
    const uint32_t since = now_ms > c->s.taken_ms ? (uint32_t)(now_ms - c->s.taken_ms) : 0u;
    hub_api_np_report_t *r = &out->r;
    if (since == 0) {
        heard_now(c, out);
        return true;
    }
    const uint32_t age0 = out->age_ms;
    out->age_ms += since;
    out->stale = out->age_ms > HUB_API_NP_STALE_MS;
    if (r->state == HUB_API_NP_ARMED) {
        r->countdown_ms -= (int32_t)since;
    }
    if (r->running) {
        /* moves on only up to HUB_API_NP_STALE_MS past the report, and never past the end */
        const uint32_t room = age0 < HUB_API_NP_STALE_MS ? HUB_API_NP_STALE_MS - age0 : 0u;
        uint32_t step = since < room ? since : room;
        const uint32_t end = r->out_ms != 0 ? r->out_ms : r->duration_ms;
        if (end != 0) {
            const uint32_t left = end > r->position_ms ? end - r->position_ms : 0u;
            step = step < left ? step : left;
        }
        r->position_ms += step;
        if (out->remaining_known) {
            out->remaining_ms = end > r->position_ms ? end - r->position_ms : 0u;
        }
    }
    heard_now(c, out);
    return true;
}

void panel_model_pending(const panel_copy_t *c, uint64_t now_ms, hub_ui_pending_t *out)
{
    *out = c->s.pending;
    const uint32_t since = now_ms > c->s.taken_ms ? (uint32_t)(now_ms - c->s.taken_ms) : 0u;
    if (out->id != 0) {
        out->expires_ms = out->expires_ms > since ? out->expires_ms - since : 0u;
    }
}

void panel_model_line_out(const panel_copy_t *c, audio_hub_line_out_t *out)
{
    *out = c->s.line_out;
    out->built = c->i.line_present;
    out->present = c->i.line_present;
    out->outputs = c->i.line_outputs;
    snprintf(out->chip, sizeof out->chip, "%s", c->i.line_chip);
}

void panel_model_captions(const panel_copy_t *c, hub_ui_captions_t *out)
{
    *out = c->s.captions;
    out->accepts = c->i.captions_accepts;
}

uint8_t panel_model_usb_channels(const panel_copy_t *c)
{
    return c->s.usb_known ? c->s.usb_channels : c->i.usb_channels;
}

const char *panel_model_usb_card(const panel_copy_t *c)
{
    return c->s.usb_known ? c->s.usb_card : c->i.usb_card;
}

const char *panel_model_usb_port(const panel_copy_t *c)
{
    return c->s.usb_known ? c->s.usb_port : c->i.usb_port;
}

bool panel_model_usb_card_decided(const panel_copy_t *c)
{
    return c->s.usb_known ? c->s.usb_card_decided : c->i.usb_card_decided;
}

/* ---- operator actions ---- */

size_t panel_action_line(const panel_action_t *act, char *out, size_t cap)
{
    const long long a = act->a, b = act->b, c = act->c;
    int n;
#define LINE(...) n = snprintf(out, cap, "POST /api/v1/action/" __VA_ARGS__)
    switch (act->kind) {
        case PANEL_ACT_ON_AIR:
            if (a) {
                LINE("start");
            } else {
                LINE("stop confirm=1");
            }
            break;
        case PANEL_ACT_SHOW_MODE:
            if (a) {
                LINE("show_mode on=1");
            } else {
                LINE("show_mode on=0&confirm=1");
            }
            break;
        case PANEL_ACT_ROUTING_TEST:
            LINE("routing_test on=%d&confirm=1", a ? 1 : 0);
            break;
        case PANEL_ACT_MONITOR_CH:
            LINE("monitor channel=%lld", a);
            break;
        case PANEL_ACT_MONITOR_BC:
            LINE("monitor broadcast=%lld", a < 0 ? -1LL : a + 1);
            break;
        case PANEL_ACT_VOLUME:
            LINE("monitor_volume volume=%lld", a);
            break;
        case PANEL_ACT_RELOAD:
            LINE("reload_profile confirm=1");
            break;
        case PANEL_ACT_ROUTE:
            LINE("route broadcast=%lld&ch=%lld&ch2=%lld&confirm=1", a + 1, b, c);
            break;
        case PANEL_ACT_APPLY:
            LINE("suggestion_apply broadcast=%lld&confirm=1", a + 1);
            break;
        case PANEL_ACT_DISMISS:
            LINE("suggestion_dismiss broadcast=%lld", a + 1);
            break;
        case PANEL_ACT_ROUTES_RESET:
            LINE("route_reset broadcast=all&confirm=1");
            break;
        case PANEL_ACT_ANSWER_PENDING:
            LINE("pending_answer id=%lld&confirm=%d", a, b ? 1 : 0);
            break;
        default:
            return 0;
    }
#undef LINE
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

/* ---- what the link brings besides answers ---- */

/* A level code (docs/link-protocol.md PANEL_LEVELS) in dBFS; LINK_PANEL_LEVEL_NONE and anything above 0 dBFS's code as
 * the floor and 0 dBFS. */
static float level_db(uint8_t code)
{
    if (code == LINK_PANEL_LEVEL_NONE) {
        return FLOOR_DB;
    }
    if (code > LINK_PANEL_LEVEL_MAX) {
        code = LINK_PANEL_LEVEL_MAX;
    }
    return code == 0 ? FLOOR_DB : (float)code * 0.5f - 60.0f;
}

/* One meter: hold is the louder of this frame's peak and the last one, so a 5 Hz reader misses no peak of two 10 Hz
 * frames (the hub's router holds its peaks the same way between polls). */
static void meter(const link_panel_level_t *m, float *rms, float *peak, float *hold)
{
    const float p = level_db(m->peak);
    *hold = p > *peak ? p : *peak;
    *peak = p;
    *rms = level_db(m->rms);
}

void panel_model_levels(panel_copy_t *c, const link_panel_levels_t *lv)
{
    audio_hub_stats_t *as = &c->s.audio;
    if (lv == NULL) {
        audio_defaults(as);
        memset(as->out_clipping, 0, sizeof as->out_clipping);
        memset(as->in16_clipping, 0, sizeof as->in16_clipping);
        memset(as->clipping, 0, sizeof as->clipping);
        memset(as->phone12_clipping, 0, sizeof as->phone12_clipping);
        memset(as->phone_clipping, 0, sizeof as->phone_clipping);
        return;
    }
    /* Streams 1..4: the broadcasts, each at the output its profile gives it (as the hub fills them, hub_panel.c). */
    for (unsigned i = 0; i < lv->stream_count && i < SHOW_MAX_BROADCASTS; i++) {
        const int o = c->s.profile.bcast[i].enabled ? hub_api_output_of(&c->s.profile, (int)i) : -1;
        if (o < 0 || o >= ROUTER_OUTPUTS) {
            continue;
        }
        const int bus = o / ROUTER_SIDES, side = o % ROUTER_SIDES;
        meter(&lv->stream[i], &as->out_rms_dbfs[bus][side], &as->out_peak_dbfs[bus][side],
              &as->out_hold_dbfs[bus][side]);
        as->out_clipping[bus][side] = (lv->stream_clip >> i) & 1u;
        as->out_silent[bus][side] = (lv->stream_silent >> i) & 1u;
    }
    /* Streams 5..16: the phone feeds. */
    for (unsigned i = SHOW_MAX_BROADCASTS; i < lv->stream_count; i++) {
        const unsigned f = i - SHOW_MAX_BROADCASTS;
        if (f >= ROUTER_PHONE_FEEDS_ALL) {
            break;
        }
        const bool on = lv->stream[i].rms != LINK_PANEL_LEVEL_NONE || lv->stream[i].peak != LINK_PANEL_LEVEL_NONE;
        as->phone12_on[f] = on;
        meter(&lv->stream[i], &as->phone12_rms_dbfs[f], &as->phone12_peak_dbfs[f], &as->phone12_hold_dbfs[f]);
        as->phone12_clipping[f] = (lv->stream_clip >> i) & 1u;
        as->phone12_silent[f] = (lv->stream_silent >> i) & 1u;
        if (f < ROUTER_PHONE_FEEDS) {
            as->phone_on[f] = on;
            as->phone_rms_dbfs[f] = as->phone12_rms_dbfs[f];
            as->phone_peak_dbfs[f] = as->phone12_peak_dbfs[f];
            as->phone_hold_dbfs[f] = as->phone12_hold_dbfs[f];
            as->phone_clipping[f] = as->phone12_clipping[f];
            as->phone_silent[f] = as->phone12_silent[f];
        }
    }
    /* The USB channels; in_channels stays the status's (the card's), the meters past it stay off. */
    for (unsigned k = 0; k < lv->input_count && k < ROUTER_MAX_IN_CH_ALL; k++) {
        meter(&lv->input[k], &as->in16_rms_dbfs[k], &as->in16_peak_dbfs[k], &as->in16_hold_dbfs[k]);
        as->in16_clipping[k] = (lv->input_clip >> k) & 1u;
        as->in16_silent[k] = (lv->input_silent >> k) & 1u;
        if (k < ROUTER_MAX_IN_CH) {
            as->rms_dbfs[k] = as->in16_rms_dbfs[k];
            as->peak_dbfs[k] = as->in16_peak_dbfs[k];
            as->hold_dbfs[k] = as->in16_hold_dbfs[k];
            as->clipping[k] = as->in16_clipping[k];
            as->silent[k] = as->in16_silent[k];
        }
    }
}

bool panel_model_action_result(const char *json, size_t len, char *err, size_t err_len)
{
    pj_t root, st, body;
    double code = 0.0;
    if (!pj_doc(json, len, &root) || !pj_get(&root, "status", &st) || !pj_num(&st, &code)) {
        if (err != NULL && err_len > 0) {
            snprintf(err, err_len, "hub answered something else");
        }
        return false;
    }
    if ((int)code == 200) {
        return true;
    }
    if (err != NULL && err_len > 0) {
        err[0] = '\0';
        if (pj_get(&root, "body", &body) && pj_is_obj(&body)) {
            pj_get_str(&body, "message", err, err_len);
            if (err[0] == '\0') {
                pj_get_str(&body, "error", err, err_len);
            }
        }
        if (err[0] == '\0') {
            snprintf(err, err_len, "hub answered %d", (int)code);
        }
    }
    return false;
}
