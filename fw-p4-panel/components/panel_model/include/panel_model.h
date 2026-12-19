/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * panel_model - the panel's local copy of the hub: the control API's JSON answers (status, info, listeners) turned into
 * the very structs hub_ui reads on the hub (docs/panel.md). Pure C, no ESP-IDF, host-tested. It holds no state of its
 * own and takes no lock: panel_store keeps the copies and swaps them.
 *
 * Hub and panel update apart, and the API grows by additions (control-api.md "Change rules"), so an answer may have
 * fields this code does not know (skipped) and may lack fields it knows (their default: 0, off, "", -120 dBFS, as a hub
 * of before). An answer that is not valid JSON, or not the answer asked for, changes nothing.
 *
 * Where the API and the C differ (screen-panel-p4-map.md):
 *  - a broadcast or a monitor's broadcast is index + 1 in the API; here, as in C, the 0-based index, -1 = none;
 *  - status.usb.channels is 16 on the wide path where the hub's usb_audio_channels() stays 8. The panel answers 16: the
 *    screen's columns are the card's channels (UI_VERS_MAX), its 8-channel loops cap themselves, and the preview runs so;
 *  - numbers the API writes as text (the chip, the addresses, the map, the quality) become numbers here again;
 *  - gaps of the API today get their default: get_querier_line "" from a hub of before 2026-11-03, a phone feed's
 *    meters taken from the USB channels it plays until PANEL_LEVELS brings its own (panel_model_levels()),
 *    show_profile_t.auracast_layout A, line_out "none" on a hub that says so.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "audio_hub.h"
#include "hub_api.h"
#include "hub_link.h"
#include "hub_ui.h"
#include "link_proto.h"
#include "net_mcast.h"
#include "show_profile.h"
#include "usb_audio.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PANEL_TEXT_MAX 64 /* the USB card's name and port, the firmware's version */

typedef enum {
    PANEL_ANSWER_OK = 0,
    PANEL_ANSWER_BAD_JSON, /* not valid JSON, or cut short: nothing changed */
    PANEL_ANSWER_REFUSED,  /* the cable's envelope with a status other than 200: nothing changed */
    PANEL_ANSWER_WRONG,    /* valid, but not this kind of answer (an error body, say): nothing changed */
} panel_answer_t;

/* From GET /api/v1/status. */
typedef struct {
    uint64_t taken_ms;    /* the local clock when this was read: what moves on between statuses moves on from here */
    uint64_t uptime_ms;   /* the hub's */
    bool on_air;
    bool routing_test;

    show_profile_t profile;
    int8_t route_ch[SHOW_MAX_BROADCASTS], route_ch2[SHOW_MAX_BROADCASTS]; /* -1: silence / no mix */
    hub_ui_finding_t finding[SHOW_MAX_BROADCASTS];
    char profile_source[HUB_UI_TEXT_LINE];
    hub_ui_monitor_t monitor;
    hub_ui_pending_t pending;
    hub_ui_card_t card;
    bool have_np;
    hub_api_np_view_t np;
    bool phones_in_use;
    hub_api_phone_live_t phones[SHOW_MAX_PHONE_STREAMS_ALL];
    hub_ui_plan_t plan;
    hub_api_lsn_summary_t listeners;
    hub_api_presentation_t presentation;
    hub_ui_captions_t captions; /* all but accepts (info) */
    hub_api_net_t network;
    char querier_line[HUB_UI_TEXT_LINE];

    audio_hub_stats_t audio;
    audio_hub_line_out_t line_out; /* all but built, present, chip, outputs (info) */
    bool usb_known;
    uint8_t usb_channels;
    char usb_card[PANEL_TEXT_MAX];
    char usb_port[PANEL_TEXT_MAX];
    bool usb_card_decided;
    usb_audio_status_t usb;
    hub_s31_info_t s31[HUB_LINKS];
    net_mcast_stats_t net;
} panel_status_t;

/* From GET /api/v1/info: fixed for a boot of the hub. */
typedef struct {
    char firmware[PANEL_TEXT_MAX];
    char hub_id[HUB_API_HUB_ID_MAX];
    hub_ui_direct_setting_t direct;
    bool captions_accepts;
    bool line_present;
    char line_chip[AUDIO_HUB_LINE_CHIP_MAX];
    uint8_t line_outputs;
    uint8_t usb_channels;
    char usb_card[PANEL_TEXT_MAX];
    char usb_port[PANEL_TEXT_MAX];
    bool usb_card_decided;
} panel_info_t;

/* From GET /api/v1/listeners?n=0. */
typedef struct {
    bool on;
    hub_api_lsn_view_t view;
} panel_lsn_t;

/* One local copy of the hub. About 9 KB: in PSRAM, never on a stack. */
typedef struct {
    bool have_status, have_info, have_listeners;
    panel_status_t s;
    panel_info_t i;
    panel_lsn_t l;
} panel_copy_t;

/** Nothing known: the defaults of a hub that has not answered. */
void panel_model_init(panel_copy_t *c);

/**
 * Take an answer, as the HTTP body or inside the cable's {"status":200,"body":...}. Anything but PANEL_ANSWER_OK leaves
 * the copy as it was. now_ms: the local clock, for what moves on between statuses (now playing, a pending's time left).
 */
panel_answer_t panel_model_status(panel_copy_t *c, const char *json, size_t len, uint64_t now_ms);
panel_answer_t panel_model_info(panel_copy_t *c, const char *json, size_t len);
panel_answer_t panel_model_listeners(panel_copy_t *c, const char *json, size_t len);

/* What needs more than one answer, or the time. */

/** status.now_playing moved on by the local clock while it runs (the timecode's frames between two statuses); false
 *  while no report is held. As hub_api_np_view(): at most HUB_API_NP_STALE_MS past the report, never past the end. */
bool panel_model_now_playing(const panel_copy_t *c, uint64_t now_ms, hub_api_np_view_t *out);

/**
 * The hub's presentation time T as its last status says it plays now (status.presentation.presentation_ms; 0 = off, at
 * most SHOW_PRESENTATION_MAX_MS). The audience hears every sound T after it reached the hub, so the panel shows the meters
 * T late (panel_link) and the film time T behind the player's report (panel_model_now_playing: position, remaining, the
 * armed countdown), 2026-11-12.
 */
uint32_t panel_model_presentation_ms(const panel_copy_t *c);

/** status.pending with its time left moved on by the local clock. */
void panel_model_pending(const panel_copy_t *c, uint64_t now_ms, hub_ui_pending_t *out);

/** status.line_out with info.line_out's present, chip and outputs. */
void panel_model_line_out(const panel_copy_t *c, audio_hub_line_out_t *out);

/** status.captions with info.captions.accepts. */
void panel_model_captions(const panel_copy_t *c, hub_ui_captions_t *out);

/** The USB card, from the status or, before one, the info. */
uint8_t panel_model_usb_channels(const panel_copy_t *c);
const char *panel_model_usb_card(const panel_copy_t *c);
const char *panel_model_usb_port(const panel_copy_t *c);
bool panel_model_usb_card_decided(const panel_copy_t *c);

/* ---- what the link brings besides answers (docs/link-protocol.md "The panel link") ---- */

/** A PANEL_LEVELS frame into the copy's meters, clip lights and silent flags: streams 1..4 at their broadcasts' outputs
 *  (the status's profile decides which), 5..16 the phone feeds, then the USB channels. A level code of 255 reads as the
 *  floor and a phone feed's off. hold: the louder of this frame's peak and the last one's. NULL: every meter to the floor
 *  and every clip light off (no LEVELS for a while: nothing on the panel may look live). */
void panel_model_levels(panel_copy_t *c, const link_panel_levels_t *lv);

/** An action's answer line {"status":N,"body":...}: true for 200; else false with the body's message (or its error code,
 *  or "hub answered N") in err. err may be NULL. */
bool panel_model_action_result(const char *json, size_t len, char *err, size_t err_len);

/* ---- operator actions as request lines (control-api.md "Actions", the cable's form) ---- */

typedef enum {
    PANEL_ACT_ON_AIR,         /* a: 1 start, 0 stop */
    PANEL_ACT_SHOW_MODE,      /* a: 1 on, 0 off */
    PANEL_ACT_ROUTING_TEST,   /* a: 1 on, 0 off */
    PANEL_ACT_MONITOR_CH,     /* a: USB channel, -1 = off */
    PANEL_ACT_MONITOR_BC,     /* a: broadcast index, -1 = off */
    PANEL_ACT_VOLUME,         /* a: 0..100 */
    PANEL_ACT_RELOAD,
    PANEL_ACT_ROUTE,          /* a: broadcast index, b: ch, c: ch2 */
    PANEL_ACT_APPLY,          /* a: broadcast index */
    PANEL_ACT_DISMISS,        /* a: broadcast index */
    PANEL_ACT_ROUTES_RESET,
    PANEL_ACT_ANSWER_PENDING, /* a: request id, b: 1 confirm, 0 decline. p4-ctl's pending_answer (contract to land) */
} panel_act_kind_t;

typedef struct {
    panel_act_kind_t kind;
    int64_t a, b, c;
} panel_action_t;

/** "POST /api/v1/action/route broadcast=2&ch=2&ch2=3&confirm=1": at most PANEL_ACTION_LINE_MAX bytes with the NUL, under
 *  a frame's 240 B payload. Returns the length, 0 if unknown or it does not fit. */
#define PANEL_ACTION_LINE_MAX 96
size_t panel_action_line(const panel_action_t *act, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
