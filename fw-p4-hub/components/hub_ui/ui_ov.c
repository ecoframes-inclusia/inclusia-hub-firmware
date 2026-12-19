/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_ov - what the "inclusia" theme's OVERVIEW shows (ui_ov.h).
 */
#include "ui_ov.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio_hub.h"
#include "esp_app_desc.h"
#include "hub_link.h"
#include "net_mcast.h"
#include "ui_fonts.h"
#include "ui_lang.h"
#include "ui_model.h"
#include "usb_audio.h"

#define SILENT_AFTER_MS 10000 /* a channel that carries a language may be silent this long during a film (Show Player) */
#define SEP             " \xC2\xB7 "

static ui_ov_t s;
static const hub_ui_ops_t *s_ops;
/* Big, and only ever used from the one task. */
static audio_hub_stats_t s_as;
static net_mcast_stats_t s_ns;
static show_profile_t s_prof;
static ui_versions_t s_new;
static hub_ui_plan_t s_plan;
static hub_api_lsn_view_t s_view;
static bool s_view_on;
static hub_api_lsn_summary_t s_summary;
static hub_api_presentation_t s_presentation;
static hub_ui_captions_t s_captions;
static hub_api_net_t s_network;
static hub_ui_monitor_t s_monitor = {.channel = -1, .broadcast = -1};
static hub_s31_info_t s_boards[HUB_LINKS];
static hub_api_phone_live_t s_phone_live[SHOW_MAX_PHONE_STREAMS_ALL];
static bool s_phone_live_on;
static char s_querier[HUB_UI_TEXT_LINE], s_source[HUB_UI_TEXT_LINE], s_hub_id[HUB_API_HUB_ID_MAX];

/* A column's ballistics from scratch: the held peaks and the followed bars. */
static void reset_bars(ui_ov_col_t *col)
{
    for (int side = 0; side < 2; side++) {
        ui_meter_hold_reset(&col->hold[side]);
        ui_meter_follow_reset(&col->rms_bar[side]);
        ui_meter_follow_reset(&col->peak_bar[side]);
    }
}

void ui_ov_init(const hub_ui_ops_t *ops)
{
    memset(&s, 0, sizeof s);
    s_ops = ops;
    s.phones = -1;
    for (int c = 0; c < UI_VERS_MAX; c++) {
        reset_bars(&s.col[c]);
    }
    ui_calm_reset(&s.calm);
}

const ui_ov_t *ui_ov_get(void)
{
    return &s;
}

const hub_ui_ops_t *ui_ov_ops(void)
{
    return s_ops;
}

const show_profile_t *ui_ov_profile(void)
{
    return &s_prof;
}

const net_mcast_stats_t *ui_ov_net(void)
{
    return &s_ns;
}

const hub_ui_plan_t *ui_ov_plan(void)
{
    return &s_plan;
}

const hub_api_lsn_view_t *ui_ov_listeners(void)
{
    return s_view_on ? &s_view : NULL;
}

const hub_api_lsn_summary_t *ui_ov_summary(void)
{
    return &s_summary;
}

const hub_api_presentation_t *ui_ov_presentation(void)
{
    return &s_presentation;
}

const hub_ui_captions_t *ui_ov_captions(void)
{
    return &s_captions;
}

const hub_api_net_t *ui_ov_network(void)
{
    return &s_network;
}

const hub_ui_monitor_t *ui_ov_monitor(void)
{
    return &s_monitor;
}

const hub_s31_info_t *ui_ov_board(int board)
{
    return &s_boards[board];
}

const hub_api_phone_live_t *ui_ov_phone_live(int i)
{
    return s_phone_live_on ? &s_phone_live[i] : NULL;
}

const char *ui_ov_querier(void)
{
    return s_querier;
}

const char *ui_ov_hub_id(void)
{
    return s_hub_id;
}

const char *ui_ov_profile_source(void)
{
    return s_source;
}

const char *ui_ov_firmware(void)
{
    return esp_app_get_description()->version;
}

/* ---- the levels ---- */

/* One bar: a USB channel, or the louder of a mono mix's two. Drawn more often than the hub's frames come (UI_OV_FOLLOW), the
 * RMS and peak bars follow them: a frame is one 5 ms block, so they would jump up and down ten times a second. The held
 * peak and the number stay the frame's own. channels: the USB channels the meters have. */
static void read_bar(int c, int side, int ch, int ch2, int channels, int64_t now_ms)
{
    ui_ov_col_t *col = &s.col[c];
    float rms = -90.0f, peak = -90.0f;
    if (s_as.state == HUB_IN_RUN && ch >= 0 && ch < channels) {
        rms = s_as.in16_rms_dbfs[ch];
        peak = s_as.in16_peak_dbfs[ch];
        if (ch2 >= 0 && ch2 < channels) {
            rms = rms > s_as.in16_rms_dbfs[ch2] ? rms : s_as.in16_rms_dbfs[ch2];
            peak = peak > s_as.in16_peak_dbfs[ch2] ? peak : s_as.in16_peak_dbfs[ch2];
        }
    }
    const float hold = ui_meter_hold(&col->hold[side], peak, now_ms);
    col->rms_db[side] = rms;
    if (UI_OV_FOLLOW) {
        rms = ui_meter_follow(&col->rms_bar[side], rms, now_ms);
        peak = ui_meter_follow(&col->peak_bar[side], peak, now_ms);
    }
    col->meter[side].rms = ui_meter_segs(rms);
    col->meter[side].peak = ui_meter_segs(peak);
    col->meter[side].hold = hold > peak ? ui_meter_segs(hold) : ui_meter_segs(peak);
}

void ui_ov_tick_levels(int64_t now_ms)
{
    ui_model_read_audio(&s_as);
    s.running = s_as.state == HUB_IN_RUN;
    /* Once a tick: on the panel P4 it takes the store's lock (fw-p4-panel usb_audio_stub.c). */
    const int usb = usb_audio_channels();
    const int channels = usb < ROUTER_MAX_IN_CH_ALL ? usb : ROUTER_MAX_IN_CH_ALL;
    for (int c = 0; c < s.vers.count; c++) {
        const ui_version_t *v = &s.vers.v[c];
        ui_ov_col_t *col = &s.col[c];
        if (!v->used) { /* whatever a channel with no version carries, its column stays an empty track: it never redraws */
            memset(col->meter, 0, sizeof col->meter);
            col->rms_db[0] = col->rms_db[1] = -90.0f;
            col->clip = col->silent = false;
            col->quiet_since_ms = 0;
            continue;
        }
        if (v->stereo) {
            read_bar(c, 0, v->ch, -1, channels, now_ms);
            read_bar(c, 1, v->ch2, -1, channels, now_ms);
        } else {
            read_bar(c, 0, v->ch, v->ch2, channels, now_ms);
        }
        const bool clip = v->ch >= 0 && s_as.in16_clipping[v->ch];
        const bool clip2 = v->ch2 >= 0 && s_as.in16_clipping[v->ch2];
        const bool quiet = s.running && v->used && v->ch >= 0 && s_as.in16_silent[v->ch] &&
                           (v->ch2 < 0 || s_as.in16_silent[v->ch2]);
        col->clip = v->used && (clip || clip2);
        col->quiet_since_ms = quiet ? (col->quiet_since_ms ? col->quiet_since_ms : now_ms) : 0;
        col->silent = quiet && now_ms - col->quiet_since_ms >= SILENT_AFTER_MS;
    }
}

/* ---- the columns ---- */

static void read_versions(void)
{
    if (s_ops->get_profile == NULL) {
        return;
    }
    s_ops->get_profile(&s_prof);
    /* The routes playing now: the operator may have changed them on this screen or another. */
    for (int i = 0; s_ops->get_route && i < SHOW_MAX_BROADCASTS; i++) {
        int ch = -1, ch2 = -1;
        s_ops->get_route(i, &ch, &ch2);
        if (s_prof.bcast[i].enabled && ch >= 0) {
            s_prof.bcast[i].usb_channel = (uint8_t)ch;
            s_prof.bcast[i].mix = ch2 >= 0;
            s_prof.bcast[i].mix_with = ch2 >= 0 ? (uint8_t)ch2 : 0;
        }
    }
    ui_versions_build(&s_prof, usb_audio_channels(), &s_new);
    if (memcmp(&s_new, &s.vers, sizeof s_new) != 0) {
        s.vers = s_new;
        s.vers_gen++;
        for (int c = 0; c < UI_VERS_MAX; c++) { /* the columns moved: nothing of the old ones holds */
            reset_bars(&s.col[c]);
            s.col[c].quiet_since_ms = 0;
        }
    }
}

static void read_chips(void)
{
    s_view_on = s_ops->get_listeners_view && s_ops->get_listeners_view(&s_view);
    const bool by_stream = s_view_on;
    const hub_ui_monitor_t mon = s_monitor;
    audio_hub_line_out_t line;
    audio_hub_get_line_out(&line);

    for (int c = 0; c < s.vers.count; c++) {
        const ui_version_t *v = &s.vers.v[c];
        ui_ov_col_t *col = &s.col[c];
        col->air = UI_OV_AIR_NONE;
        if (v->used && v->bcast >= 0) {
            const int air = (int)ui_get_int(UI_BC_AIR, v->bcast);
            col->air = air == UI_AIR_ON_AIR     ? UI_OV_AIR_ON
                       : air == UI_AIR_NO_LINK  ? UI_OV_AIR_NO_LINK
                       : air == UI_AIR_DISABLED ? UI_OV_AIR_NONE
                                                : UI_OV_AIR_WAITING;
        }
        col->phones = 0;
        col->phones_known = v->used && by_stream;
        for (int k = 0; k < HUB_UI_STREAMS && by_stream; k++) {
            if (v->streams >> k & 1U) {
                col->phones = (uint16_t)(col->phones + s_view.stream[k + 1].phones);
            }
        }
        col->speaker = v->used && ((mon.channel >= 0 && (mon.channel == v->ch || mon.channel == v->ch2)) ||
                                   (mon.broadcast >= 0 && mon.broadcast == v->bcast));
        col->line = v->used && line.state == AUDIO_HUB_LINE_ON && line.stream > 0 && (v->streams >> (line.stream - 1) & 1U);
        col->route = v->used && v->bcast >= 0 && ui_get_int(UI_BC_FINDING, v->bcast) != 0;
    }
}

/* What the theme's pages show: one read a second, whichever page shows. */
static void read_more(void)
{
    const hub_ui_ops_t *o = s_ops;
    if (o->get_plan) {
        o->get_plan(&s_plan);
    }
    if (o->get_listeners_summary) {
        o->get_listeners_summary(&s_summary);
    }
    if (o->get_presentation) {
        o->get_presentation(&s_presentation);
    }
    if (o->get_captions) {
        o->get_captions(&s_captions);
    }
    if (o->get_network) {
        o->get_network(&s_network);
    }
    if (o->get_monitor) {
        o->get_monitor(&s_monitor);
    }
    for (int b = 0; b < HUB_LINKS; b++) {
        hub_link_get(b, &s_boards[b]);
    }
    s_phone_live_on = o->get_phone_streams_all && (o->get_phone_streams_all(s_phone_live) || true);
    if (o->get_querier_line) {
        o->get_querier_line(s_querier, sizeof s_querier);
    }
    if (o->get_hub_id) {
        o->get_hub_id(s_hub_id);
    }
    if (o->get_profile_source) {
        o->get_profile_source(s_source, sizeof s_source);
    }
}

/* ---- the status cells ---- */

static const char *col_name_of_stream(int stream) /* 1..16 */
{
    for (int c = 0; c < s.vers.count; c++) {
        if (s.vers.v[c].used && (s.vers.v[c].streams >> (stream - 1) & 1U)) {
            return s.vers.v[c].name;
        }
    }
    return "?";
}

/* The boards a profile uses: 'A', 'B'; bit 0 / 1. */
static unsigned boards_used(void)
{
    unsigned used = 0;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        if (s_prof.bcast[i].enabled && s_prof.bcast[i].board >= 'A' && s_prof.bcast[i].board < 'A' + HUB_LINKS) {
            used |= 1U << (s_prof.bcast[i].board - 'A');
        }
    }
    return used;
}

static void cell_auracast(char *out, size_t size, uint8_t *level)
{
    int on = 0, enabled = 0;
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        if (s_prof.bcast[i].enabled) {
            enabled++;
            on += ui_get_int(UI_BC_AIR, i) == UI_AIR_ON_AIR;
        }
    }
    snprintf(s.air_top, sizeof s.air_top, TR(OV_ON_AIR), on, enabled);
    snprintf(s.air_line, sizeof s.air_line, TR(OV_AIR_LINE), on, enabled);
    if (enabled == 0) {
        snprintf(s.air_line, sizeof s.air_line, "%s", TR(OV_AIR_NONE));
        snprintf(out, size, "%s", TR(OV_AIR_NONE));
        *level = UI_LEVEL_NEUTRAL;
        return;
    }
    size_t used = (size_t)snprintf(out, size, TR(OV_AIR_LINE), on, enabled);
    *level = on == enabled ? UI_LEVEL_OK : UI_LEVEL_WARN;
    const unsigned boards = boards_used();
    for (int b = 0; b < HUB_LINKS && used < size; b++) {
        if (!(boards >> b & 1U)) {
            continue;
        }
        used += (size_t)snprintf(out + used, size - used, "%s%c %s", (boards & ((1U << b) - 1U)) ? " " : SEP, 'A' + b,
                                 s_boards[b].link_up ? UI_ICON_CHECK : UI_ICON_CLOSE);
    }
    if (s_presentation.presentation_ms && used < size) {
        snprintf(out + used, size - used, SEP "T %u ms", (unsigned)s_presentation.presentation_ms);
    }
}

static void cell_phones(char *out, size_t size, uint8_t *level)
{
    const hub_api_lsn_summary_t ls = s_summary;
    const bool on = ls.on;
    s.phones = on ? ls.totals.phones : -1;
    if (!s_ns.running) {
        snprintf(out, size, "%s", TR(OV_PHONES_OFF));
        *level = UI_LEVEL_NEUTRAL;
        return;
    }
    *level = UI_LEVEL_OK;
    size_t used = 0;
    if (on) {
        used = (size_t)snprintf(out, size, TR(OV_PHONES_LINE), (int)ls.totals.phones);
    }
    if (s_plan.card.air_permille && used < size) {
        char air[32];
        snprintf(air, sizeof air, TR(OV_AIRTIME), (int)((s_plan.card.air_permille + 5) / 10));
        used += (size_t)snprintf(out + used, size - used, "%s%s", used ? SEP : "", air);
        if (s_plan.card.air_over) {
            *level = UI_LEVEL_WARN;
        }
    }
    if (s_ns.encoder_registered && used < size) {
        snprintf(out + used, size - used, "%s%s", used ? SEP : "", s_ns.encoder_adopted ? TR(OV_CARD_OK) : TR(OV_CARD_LOST));
        if (!s_ns.encoder_adopted) {
            *level = UI_LEVEL_WARN;
        }
    }
}

static void cell_sound(char *out, size_t size, uint8_t *level)
{
    audio_hub_line_out_t line;
    audio_hub_get_line_out(&line);
    const bool ready = s_monitor.ready;
    size_t used = 0;
    if (line.present && line.state == AUDIO_HUB_LINE_ON && line.stream > 0) {
        char db[16];
        snprintf(db, sizeof db, line.level_db < 0 ? "\xE2\x88\x92%d" : "%d", abs((int)line.level_db)); /* the minus sign */
        used = (size_t)snprintf(out, size, TR(OV_LINE), col_name_of_stream(line.stream), db);
    } else if (line.present) {
        used = (size_t)snprintf(out, size, "%s", TR(OV_LINE_OFF));
    }
    const char *heard = NULL;
    for (int c = 0; c < s.vers.count && !heard; c++) {
        heard = s.col[c].speaker ? s.vers.v[c].name : NULL;
    }
    if (ready && used < size) {
        char sp[80];
        if (heard) {
            snprintf(sp, sizeof sp, TR(OV_SPEAKER), heard);
        } else {
            snprintf(sp, sizeof sp, "%s", TR(OV_SPEAKER_OFF));
        }
        snprintf(out + used, size - used, "%s%s", used ? SEP : "", sp);
    }
    *level = line.state == AUDIO_HUB_LINE_ERROR ? UI_LEVEL_WARN : UI_LEVEL_NEUTRAL;
}

static void cell_film(char *out, size_t size, uint8_t *level)
{
    s.film_short[0][0] = s.film_short[1][0] = '\0';
    if (!ui_get_int(UI_NP_SHOWN, 0)) {
        snprintf(out, size, "%s", TR(OV_FILM_NONE));
        *level = UI_LEVEL_NEUTRAL;
        return;
    }
    char left[48] = "";
    if (ui_get_str(UI_NP_BIG, 0)[0]) {
        snprintf(left, sizeof left, TR(OV_FILM_LEFT), ui_get_str(UI_NP_BIG, 0));
    }
    /* The time on its own line: it never wraps at the colons of 0:02:05. */
    const char *title = ui_get_str(UI_NP_TITLE, 0);
    snprintf(out, size, "%s" SEP "%s%s%s", ui_get_str(UI_NP_STATE, 0), title, left[0] ? "\n" : "", left);
    snprintf(s.film_short[0], sizeof s.film_short[0], "%s%s%s", title, left[0] ? "\n" : "", left);
    snprintf(s.film_short[1], sizeof s.film_short[1], "%s", title);
    *level = (uint8_t)ui_get_int(UI_NP_STATE_LEVEL, 0);
}

/* ---- the summary line ---- */

static int add_list_trouble(ui_trouble_t *t, int n, const char *const *names, int names_n, ui_trouble_t proto)
{
    if (names_n == 0 || n >= UI_TROUBLES_MAX) {
        return n;
    }
    t[n] = proto;
    t[n].names_n = (uint8_t)names_n;
    ui_names_join(names, names_n, t[n].names, sizeof t[n].names);
    return n + 1;
}

static int read_troubles(ui_trouble_t *t, int64_t now_ms)
{
    int n = 0;
    const char *names[UI_NAME_LISTED], *fine[UI_NAME_LISTED];

    /* Board without a link: its languages, and the other board's that are fine. */
    const unsigned boards = boards_used();
    for (int b = 0; b < HUB_LINKS; b++) {
        if (!(boards >> b & 1U) || s_boards[b].link_up) {
            continue;
        }
        int nn = 0, ff = 0;
        for (int c = 0; c < s.vers.count; c++) {
            const ui_version_t *v = &s.vers.v[c];
            if (v->used && v->board == 'A' + b && nn < UI_NAME_LISTED) {
                names[nn++] = v->name;
            } else if (v->used && v->board && v->board != 'A' + b && s.col[c].air == UI_OV_AIR_ON && ff < UI_NAME_LISTED) {
                fine[ff++] = v->name;
            }
        }
        const int before = n;
        n = add_list_trouble(t, n, names, nn,
                             (ui_trouble_t){.kind = UI_TR_BOARD_NO_LINK, .index = (uint8_t)b, .board = (char)('A' + b)});
        if (n > before && ff) {
            t[before].fine_n = (uint8_t)ff;
            ui_names_join(fine, ff, t[before].fine, sizeof t[before].fine);
        }
    }

    /* The USB: a film plays and nothing comes in. */
    if (ui_get_int(UI_NP_SHOWN, 0) && !ui_get_int(UI_NP_STALE, 0) && ui_get_int(UI_NP_STATE_LEVEL, 0) == UI_LEVEL_OK &&
        !s.running && n < UI_TROUBLES_MAX) {
        t[n++] = (ui_trouble_t){.kind = UI_TR_USB_IDLE};
    }

    /* A phone stream with nothing to send (the laptop's encoder stopped). */
    int quiet = 0;
    for (int k = SHOW_MAX_BROADCASTS; k < s_plan.known && k < HUB_UI_STREAMS && quiet < UI_NAME_LISTED; k++) {
        if (s_plan.src[k].source == HUB_API_SOURCE_NONE && s_prof.phone[k - SHOW_MAX_BROADCASTS].enabled) {
            names[quiet++] = s_prof.phone[k - SHOW_MAX_BROADCASTS].name;
        }
    }
    n = add_list_trouble(t, n, names, quiet, (ui_trouble_t){.kind = UI_TR_WIFI_QUIET});

    /* The encoder card. */
    if (s_ns.encoder_registered && !s_ns.encoder_adopted && n < UI_TROUBLES_MAX) {
        int stopped = 0;
        for (int k = 1; k <= HUB_UI_STREAMS && stopped < UI_NAME_LISTED; k++) {
            if (s_ns.encoder_ended >> (k - 1) & 1U) {
                names[stopped++] = col_name_of_stream(k);
            }
        }
        t[n] = (ui_trouble_t){.kind = UI_TR_CARD_LOST, .names_n = (uint8_t)stopped};
        ui_names_join(names, stopped, t[n].names, sizeof t[n].names);
        n++;
    }

    /* Each column: clipping, silent during a film. */
    for (int c = 0; c < s.vers.count && n < UI_TROUBLES_MAX; c++) {
        const ui_version_t *v = &s.vers.v[c];
        const char *one[1] = {v->name};
        if (s.col[c].clip) {
            n = add_list_trouble(t, n, one, 1, (ui_trouble_t){.kind = UI_TR_CLIP, .index = (uint8_t)c});
        }
        if (s.col[c].silent && n < UI_TROUBLES_MAX) {
            n = add_list_trouble(t, n, one, 1,
                                 (ui_trouble_t){.kind = UI_TR_SILENT,
                                                .index = (uint8_t)c,
                                                .seconds = (int32_t)((now_ms - s.col[c].quiet_since_ms) / 1000)});
        }
    }

    if (s_ns.direct_on && s_ns.direct_max && s_ns.direct_copies >= s_ns.direct_max && n < UI_TROUBLES_MAX) {
        t[n++] = (ui_trouble_t){.kind = UI_TR_PHONES_FULL, .count = s_ns.direct_copies, .cap = s_ns.direct_max};
    }
    if (s_plan.card.air_over && n < UI_TROUBLES_MAX) {
        t[n++] = (ui_trouble_t){.kind = UI_TR_AIR_OVER, .count = s_plan.card.air_permille};
    }
    if (s_ns.running && !s_ns.link_up && n < UI_TROUBLES_MAX) {
        t[n++] = (ui_trouble_t){.kind = UI_TR_ETH_DOWN};
    }
    return n;
}

static void read_summary(int64_t now_ms)
{
    static ui_trouble_t now[UI_TROUBLES_MAX], shown[UI_TROUBLES_MAX];
    const int n = read_troubles(now, now_ms);
    const int count = ui_calm_update(&s.calm, now, n, now_ms, shown);

    /* The languages playing: the Show Player's rule, distinct names on the air (Auracast or phones). */
    uint32_t on = 0;
    for (int c = 0; c < s.vers.count; c++) {
        on |= (uint32_t)(s.vers.v[c].used && (s.col[c].air == UI_OV_AIR_ON || s_ns.running)) << c;
    }
    s.languages = ui_versions_languages(&s.vers, on);

    const int listed = count < UI_OV_SHOWN ? count : UI_OV_SHOWN;
    if (listed != s.shown_n || memcmp(s.shown, shown, sizeof shown[0] * (size_t)listed) != 0) {
        s.shown_gen++;
    }
    s.shown_n = listed;
    memcpy(s.shown, shown, sizeof shown[0] * (size_t)listed);

    ui_verdict_alarms(count, s.alarms, sizeof s.alarms);
    if (count == 0) {
        ui_verdict_good(s.languages, s.phones, s.headline, sizeof s.headline);
        s.todo[0] = '\0';
        s.level = UI_LEVEL_OK;
        return;
    }
    ui_verdict_problems(count, &shown[0], s.headline, sizeof s.headline);
    char todo[UI_TROUBLE_TEXT];
    ui_trouble_todo(&shown[0], todo, sizeof todo);
    snprintf(s.todo, sizeof s.todo, "%s: %s", TR(OV_WHAT_TO_DO), todo);
    s.level = ui_trouble_danger(&shown[0]) ? UI_LEVEL_ERROR : UI_LEVEL_WARN;
}

void ui_ov_tick_slow(int64_t now_ms)
{
    if (s_ops == NULL) {
        return;
    }
    read_versions();
    net_mcast_get_stats(&s_ns);
    read_more();
    read_chips();

    cell_auracast(s.cell[0], sizeof s.cell[0], &s.cell_level[0]);
    cell_phones(s.cell[1], sizeof s.cell[1], &s.cell_level[1]);
    cell_sound(s.cell[2], sizeof s.cell[2], &s.cell_level[2]);
    cell_film(s.cell[3], sizeof s.cell[3], &s.cell_level[3]);
    read_summary(now_ms);

    const int channels = usb_audio_channels();
    if (channels > 0) {
        snprintf(s.usb, sizeof s.usb, TR(OV_USB_CH), channels);
    } else {
        snprintf(s.usb, sizeof s.usb, "%s", TR(OV_USB_NONE));
    }
    s.usb_level = s.running ? UI_LEVEL_OK : UI_LEVEL_NEUTRAL;
    if (s.phones == 1) {
        snprintf(s.phones_top, sizeof s.phones_top, "%s", TR(OV_PHONES_ONE));
    } else if (s.phones >= 0) {
        snprintf(s.phones_top, sizeof s.phones_top, TR(OV_PHONES), s.phones);
    } else {
        s.phones_top[0] = '\0';
    }
    s.phones_level = s.phones > 0 ? UI_LEVEL_OK : UI_LEVEL_NEUTRAL;
}
