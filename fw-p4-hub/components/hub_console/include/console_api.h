/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * console_api - the hub's answers to the requests of docs/control-api.md, for the laptop cable and
 * the LAN (hub_web answers with it too).
 *
 * One request line in, one answer line out: {"status": <HTTP status>, "body": <the HTTP answer>}.
 * The hub is reached through console_hub_t: hub_ctl_do() for every action (hub_ctl's guards, texts
 * and journal), the profile library, and a snapshot of everything the status shows, copied into
 * plain data by the caller (console_hub.c on the hub, a fake in the host tests). Everything here is
 * pure C: the request routing, parsing the fields into a hub_api_req_t, and the JSON of the answers,
 * info and status.
 *
 * Transport-neutral: the caller says who asks (console_api_answer_as()); the laptop cable is
 * {HUB_API_FROM_CABLE, "hubctl", NULL}.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_api.h"
#include "hub_logtap.h"
#include "hub_storage_types.h"
#include "link_proto.h"
#include "router.h"
#include "show_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CONSOLE_LINKS 2 /* S31 boards A and B */

/* The cable's answer prefix {"status":NNN,"body": and its closing brace. */
#define CONSOLE_ANSWER_OVERHEAD 22

/** One meter (docs/control-api.md "Clip lights and meters"). dBFS; below -120 or NaN reads -120. */
typedef struct {
    float rms_dbfs;
    float peak_dbfs;
    float hold_dbfs;
    uint32_t clips;
    bool clipping;
    bool silent;
} console_meter_t;

typedef enum {
    CONSOLE_USB_IDLE = 0,
    CONSOLE_USB_BUFFERING,
    CONSOLE_USB_STREAMING,
} console_usb_state_t;

/** One S31 as hub_link reports it (hub_s31_info_t, without the driver types). */
typedef struct {
    const char *state; /* hub_link_state_name(): offline, handshake, configuring, ready */
    bool link_up;
    bool version_mismatch;
    uint32_t link_downs;
    uint32_t retransmits;
    uint32_t rejected;
    bool have_info;
    link_hello_ack_t info;
    bool have_status;
    link_status_t status;
    uint32_t status_age_ms;
    char last_event[LINK_EVENT_TEXT_LEN];
} console_tx_t;

typedef struct {
    bool eth_up;
    bool running;
    bool ip_ok;
    uint32_t ip; /* host order */
    uint32_t dropped_blocks;
    uint32_t packets[SHOW_MAX_BROADCASTS];
    uint32_t errors[SHOW_MAX_BROADCASTS];
} console_mcast_t;

typedef struct {
    bool ready;
    int channel;   /* raw USB channel, -1 = none */
    int broadcast; /* profile index 0..3, -1 = none */
    bool no_source;
    int volume;
} console_monitor_t;

/* ---- Added 2026-09-28: hub_ctl_get_status(), hub_ctl_do(), the profile library ---- */

#define CONSOLE_PROFILES_MAX 64 /* GET /profiles lists the first 64 files by name */
#define CONSOLE_SOURCE_MAX   (HUB_STORAGE_PROFILE_NAME_MAX + 1)

/** The last profile push to the S31s (status.apply; hub_ctl_apply_t). */
typedef struct {
    uint32_t id; /* 0 = null */
    char what[48];
    uint32_t started_ms;
    uint32_t finished_ms;
    const char *board[CONSOLE_LINKS]; /* "waiting", "sending", "done", "rejected" */
} console_apply_t;

/** A remote request waiting for a tap on the hub (status.pending; hub_ctl_pending_t). */
typedef struct {
    uint32_t id; /* 0 = null */
    hub_api_cmd_t cmd;
    char what[48];
    char who[96]; /* status.pending.origin */
    uint32_t expires_ms;
} console_pending_t;

/** What an action did (hub_ctl_result_t, without hub_ctl's ESP-IDF header). */
typedef struct {
    hub_api_err_t err;
    char message[128];      /* the operator's sentence when err != OK */
    char confirm_text[256]; /* CONFIRM_REQUIRED (256 since 2026-10-01: HUB_API_SYNC_CONFIRM_TEXT is 136) */
    const char *field;      /* BAD_ARG, or NULL */
    int line;               /* INVALID */
    unsigned impact;        /* reload_profile, profile_apply: HUB_API_IMPACT_* */
    unsigned restarts;      /* bit i: broadcast i restarts */
    uint32_t apply_id;      /* the push it started, 0 = none */
    hub_api_route_t route;  /* route, suggestion_apply */
    uint32_t pending_id;    /* != 0: waits for a tap on the hub (HTTP 202) */
    uint32_t bytes;         /* profile_save */
    /* Added 2026-10-02 (now_playing, ADR-0017): */
    uint32_t retry_after_ms;  /* BUSY of now_playing: more than 2 reports a second from one sender */
    bool now_playing_changed; /* OK of now_playing: the item, state, sender, ... changed (the event is due) */
    /* Added 2026-10-05 (phone-only streams, ADR-0019; names between films in show mode, U16): */
    unsigned phone_changes; /* reload_profile, profile_apply (also CONFIRM_REQUIRED): bit i = phone stream i
                               changes; `phone_changes` 1..12 (1..4 before 2026-10-07), written only when
                               non-zero */
    const char *show_rule;  /* SHOW_MODE in show mode: "names_only", "film", "sound" (`rule`), or NULL; since
                               2026-10-07 also a reload or apply taken in show mode (its CONFIRM_REQUIRED and
                               OK): "names" or "plan" (ADR-0025) */
    /* Added 2026-10-24 (the Auracast chain, control-api.md "The Auracast chain"): */
    uint32_t latency_us;                  /* auracast_latency (OK): the Auracast latency in use now */
    hub_api_path_source_t latency_source; /* ... its source: estimate or measured */
    bool stored;                          /* auracast_latency, chan_map (OK): kit.ini holds the setting */
    uint8_t channels;                     /* chan_map (OK): the Bluetooth data channels left in use */
    bool crowded;                         /* chan_map (OK): channels < HUB_API_CHAN_GOOD */
    /* Added 2026-10-26 (the hub's address and restart, control-api.md "The hub's address and restart"); FILM_PLAYING
     * of both carries show_rule "film" or "sound" (`rule`): */
    hub_api_net_plan_t hub_addr;          /* hub_address (OK): the way of the next start; restart (OK): next_start */
    uint32_t restart_in_ms;               /* restart (OK): the hub restarts this long after the answer */
    /* Added 2026-10-29 (captions on phones, ADR-0026; control-api.md "Captions on phones"): hub_ctl_result_t's cc_*.
     * FILM_PLAYING of a caption change carries show_rule "film" (`rule`). */
    bool cc_complete;     /* caption_upload (OK): the list is complete and taken, else more chunks to come */
    uint32_t cc_received; /* ... bytes taken so far */
    uint8_t cc_session;   /* the completed list: its session, film, lang, kind, cues, pieces */
    uint32_t cc_film;
    char cc_lang[4];
    uint8_t cc_kind; /* hub_api_cc_kind_t */
    uint32_t cc_cues;
    uint32_t cc_pieces;
    uint32_t cc_live_id; /* caption_live (OK): the live cue's number */
} console_result_t;

/** One caption session of status.captions.sessions[] (hub_ctl_cc_session_t, without hub_ctl's header). */
typedef struct {
    bool used;    /* a list, or a live session */
    uint8_t kind; /* hub_api_cc_kind_t */
    char lang[4];
    char label[HUB_API_CC_LABEL_MAX + 1];
    uint32_t film; /* 0 for live */
    uint64_t hash; /* 0 for live */
    uint32_t bytes, cues, pieces;
    uint8_t air; /* 0 waiting, 1 on_air (hub_api_cc_air_name()) */
    bool plays;  /* its film is the timeline's film */
} console_cc_session_t;

/** info.captions and status.captions (hub_ctl_captions_t, without hub_ctl's header). */
typedef struct {
    bool accepts; /* info.captions.accepts */
    bool on_air;  /* the phone streams send caption sessions (net_mcast) */
    uint32_t stored_bytes;
    console_cc_session_t session[HUB_API_CC_SESSIONS]; /* index = session - 1 */
    bool upload; /* an unfinished upload: */
    uint8_t upload_session;
    uint32_t upload_received, upload_size;
    bool have_timeline; /* false: status.captions.timeline null */
    hub_api_cc_timeline_t timeline;
    /* Added 2026-10-29 (contract/p4-ctl-captions-ad): */
    bool kind_ad; /* info.captions.kinds has "ad" (hub_ctl_captions_t.kind_ad); written only with ad_fields */
} console_captions_t;

/** Everything info and status show, copied at one moment. */
typedef struct {
    /* the build (info) */
    const char *firmware;
    const char *usb_card;
    uint8_t usb_channels; /* the USB channels the router takes: 16 on the 16-channel card's wide path (2026-10-07) */
    bool has_monitor_out;
    bool has_multicast;
    bool pin_set;

    /* the live hub (status) */
    uint64_t uptime_ms;
    hub_api_state_t state;
    bool on_air;       /* START asked last */
    bool routing_test; /* the routing test runs */
    show_profile_t profile;
    const char *profile_source;
    hub_api_route_t route[SHOW_MAX_BROADCASTS];     /* live routes */
    hub_api_finding_t finding[SHOW_MAX_BROADCASTS]; /* with dismissals */
    bool usb_mounted;
    console_usb_state_t usb_state;
    uint32_t fifo_us;
    int32_t fb_millihz;
    uint32_t underruns;
    console_meter_t in[ROUTER_MAX_IN_CH_ALL]; /* USB channel c + 1, c < usb_channels (16 since 2026-10-07) */
    console_meter_t out[ROUTER_OUTPUTS]; /* router output bus * ROUTER_SIDES + side */
    bool check_running;
    uint8_t check_windows;
    console_tx_t tx[CONSOLE_LINKS];
    console_mcast_t mcast;
    console_monitor_t monitor;

    /* Added 2026-09-28 (hub_ctl_get_status()). Zero = null / not set. */
    char source[CONSOLE_SOURCE_MAX]; /* profile_source; when empty, profile_source above */
    console_apply_t apply;
    console_pending_t pending;
    uint32_t result_id; /* pending_result */
    const char *result; /* "confirmed", "declined", "expired" */

    /* Added 2026-09-29 (ADR-0011, the usbauto build): usb_card above is usb_audio_product(). */
    const char *usb_port;      /* usb_audio_port(): always "USB-A port 1" since ADR-0021; NULL = not known */
    bool usb_card_provisional; /* !usb_audio_card_decided(): always false since ADR-0021 (no H2 card) */

    /* Added 2026-09-30: info.venue (hub_ctl_get_venue(), ADR-0012; an empty value reads as its
     * default) and info.lan_open (hub_ctl_lan_open(), ADR-0013: the same on every transport). */
    hub_storage_venue_t venue;
    bool lan_open;

    /* Added 2026-10-01 (ADR-0014, control-api.md "Phones listening" and "The microSD card"):
     * info.direct (hub_ctl_get_direct_setting(); a max_copies or frames of 0, a fake that sets none,
     * reads as the build's default 100 or 1), status.direct (hub_ctl_get_direct()) and status.microsd
     * (hub_ctl_get_card()). */
    hub_api_direct_setting_t direct_setting;
    hub_api_direct_t direct;
    bool microsd_mounted;
    bool microsd_read_only;

    /* Added 2026-10-01 (ADR-0015, control-api.md "Presentation time"): status.presentation
     * (hub_ctl_get_presentation()). status.profile.presentation_ms is profile.presentation_ms above. */
    hub_api_presentation_t presentation;

    /* Added 2026-10-02 (ADR-0017, control-api.md "Now playing"): status.now_playing
     * (hub_ctl_get_now_playing()); written only when now_playing is true (absent otherwise). */
    bool now_playing;
    hub_api_np_view_t np;

    /* Added 2026-10-05 (ADR-0019, control-api.md "Phone-only streams"): hub_ctl_get_phone_streams().
     * phone_streams false = the live profile has none in use: status.phone_streams, .profile.phone_streams,
     * .profile.multicast.phone_groups, .multicast.phone_streams and .direct.per_phone_stream are all left
     * out (the JSON byte for byte as before); true = all of them, for all four. Their profile keys and
     * groups are profile.phone[] above. */
    bool phone_streams;
    hub_api_phone_live_t phone[SHOW_MAX_PHONE_STREAMS_ALL]; /* [phone.1..12] since 2026-10-07: see below */

    /* Added 2026-10-07 (ADR-0023, ADR-0025, control-api.md "Film audio plan and laptop-encoded streams"):
     * plan_fields true (the hub, always) = info.features.show_plan, info.laptop_input
     * (hub_ctl_get_laptop_input()), each status.multicast stream's source and health, status.multicast.laptop,
     * status.plan (hub_ctl_get_plan()) and the profile's plan keys (status.profile.multicast.hub_encode_max,
     * .quality, status.profile.ui_lang) are written; false (a fake of before this addition) = none of them,
     * the JSON byte for byte as before. stream[i]: 0..3 the broadcasts' streams, 4.. the phone-only ones. */
    bool plan_fields;
    hub_api_laptop_input_t laptop_input;
    hub_api_plan_t plan;
    hub_api_laptop_t laptop;
    hub_api_stream_src_t stream[HUB_API_STREAMS_ALL];

    /* Since 2026-10-07 (ADR-0020's sixteen versions, control-api.md "The profile's plan keys" > "On the hub"):
     * phone[] and stream[] hold all twelve phone-only streams (hub_ctl_get_phone_streams_all(),
     * hub_ctl_plan_t.stream_all). The phone-stream arrays carry 12 entries when plan_fields is true and
     * usb_channels is 16 or a phone stream 5..12 is in use (show_profile_phone_in_use()), else the first 4,
     * as before. No new field: a fake of before (plan_fields false, or 4/8 channels with phone 5..12 unused)
     * writes the JSON byte for byte as before. */

    /* Added 2026-10-08 (ADR-0028, control-api.md "status.audio"): audio_fields true (the hub, always) =
     * status.audio.stall from hub_ctl_get_stall() at the end of status; false (a fake of before) = no `audio`. */
    bool audio_fields;
    hub_api_stall_t stall;

    /* Added 2026-10-08 (ADR-0028 points 4-7, control-api.md "status.load"): load_fields true (the hub, always) =
     * status.load after `audio`, `sound` / `shared_with` at the end of each status.multicast stream object and
     * tap_overruns / late_blocks / log_lines_lost at the end of status.multicast, from hub_ctl_get_load(); false
     * (a fake of before) = none of them. sound[i] / shared_with[i]: stream i + 1 (0..3 the broadcasts', 4.. the
     * phone-only ones; net_mcast_sound_t's numbers, hub_api_sound_name()). */
    bool load_fields;
    hub_api_load_t load;
    uint8_t sound[HUB_API_STREAMS_ALL];
    uint8_t shared_with[HUB_API_STREAMS_ALL];
    uint32_t tap_overruns, late_blocks, log_lines_lost;

    /* Added 2026-10-19 (ADR-0034, control-api.md "Listeners: the phones' reports"): listeners_fields true (the hub,
     * always) = status.listeners after `load` (from hub_ctl_get_listeners_summary(); `on` false and zeros in a build
     * without phone streams) and info.features.listeners = listeners_supported (hub_ctl_listeners_supported()) at the
     * end of features; false (a fake of before) = neither, and GET /api/v1/listeners answers NOT_FOUND unless the
     * hub's `listeners` member is set. */
    bool listeners_fields;
    bool listeners_supported;
    hub_api_lsn_summary_t listeners;

    /* Added 2026-10-24 (the Auracast chain, control-api.md "The Auracast chain"): chain_fields true (the hub, always)
     * = info.features.auracast_latency / chan_map at the end of features, status.chan_map after `listeners` (from
     * hub_ctl_get_chan_map_setting()) and chan_map / level_window_ms / health[] at the end of each
     * transmitters[].status (from tx[].status, link_status_t's appended fields; hub_api_broadcast_at() over profile);
     * false (a fake of before) = none of them. status.presentation's path fields follow presentation.paths. */
    bool chain_fields;
    hub_api_chan_map_t chan_map;

    /* Added 2026-10-25 (ADR-0035, control-api.md "The encoder card in the plan", "Is there a card"): encoder_fields
     * true (the hub, always) = status.plan's end fields card_encoded / card_kbps / air_rate_mbps and, since 2026-10-26, air_permille /
     * air_over / air_since_ms (from card; plan.text is hub_api_plan_text_card()) and info.features.encoder_card = encoder_card (hub_ctl_encoder_card_supported()) at
     * the end of features; status.multicast.encoder (from encoder) is the last field of status.multicast, written only
     * while encoder_card is true. false (a fake of before) = none of them. hub_ctl_plan_t.card / .encoder. */
    bool encoder_fields;
    bool encoder_card;
    hub_api_plan_card_t card;
    hub_api_encoder_t encoder;

    /* Added 2026-10-26 (the hub's address and restart, control-api.md "The hub's address and restart"): net_fields
     * true (the hub, always) = info.features.hub_address (= net_supported, hub_ctl_network_supported()) and
     * .restart (true) at the end of features, the five hub_* keys at the end of info.venue (from venue.hub_ip ..
     * hub_addr_key) and status.network after chan_map (from hub_ctl_get_network()); false (a fake of before) =
     * none of them, the JSON byte for byte as before. */
    bool net_fields;
    bool net_supported;
    hub_api_net_t network;

    /* Added 2026-10-29 (captions on phones, ADR-0026; control-api.md "info.captions", "status.captions"):
     * captions_fields true (the hub, always) = info.captions after laptop_input and status.captions after plan (from
     * hub_ctl_get_captions()); false (a fake of before) = neither, the JSON byte for byte as before. */
    bool captions_fields;
    console_captions_t captions;

    /* Added 2026-10-29 (contract/p4-ctl-captions-ad; control-api.md "Audio description lists (kind ad)", "Each
     * version's role and the film's original language"): ad_fields true (the hub, always) = info.captions.kinds at the
     * end of info.captions (with "ad" while captions.kind_ad), `role` at the end of every version object
     * (status.broadcasts[], .phone_streams[], status.profile.broadcasts[], .phone_streams[]: hub_api_role_name() of
     * roles.role[stream - 1]) and original_lang at the end of status.profile (from hub_ctl_get_roles()); false (a fake
     * of before) = none of them, the JSON byte for byte as before. */
    bool ad_fields;
    hub_api_roles_t roles;

    /* Added 2026-11-02 (ADR-0036; control-api.md "Stereo, the hub's id and the line out", contract/p4-ctl-stereo of
     * 2026-10-28; all or none): stereo_fields true (the hub, always) = info.stereo, info.hub_id, info.line_out at the
     * end of info (after captions), status.line_out at the very end of status (after network), `stereo` and
     * `usb_channel_r` on every version object before its `role` (from profile, hub_api_version_right()), `air_stereo`
     * after them on status.broadcasts[] and `channels` at the end of each status.multicast stream object (stereo, by
     * hub stream as stream[]; from hub_ctl_get_stereo(), hub_ctl_get_hub_id(), hub_ctl_get_line_out()); false (a fake
     * of before) = none of them, the JSON byte for byte as before. */
    bool stereo_fields;
    hub_api_stereo_t stereo;
    char hub_id[HUB_API_HUB_ID_MAX];
    hub_api_line_out_info_t line_info;
    hub_api_line_out_t line_now;

    /* Added 2026-11-03 (ADR-0041; control-api.md "The panel", contract/p4-ctl-panel; all or none): panel_fields true (the
     * hub, always) = status.panel and status.change_count at the very end of status, auracast_layout at the end of
     * status.profile (from profile), querier at the end of status.network, encoder_ended and encoder_late after
     * status.multicast.encoder, and mono_reason after `channels` on a stream with one (from stereo); false (a fake of
     * before) = none of them, the JSON byte for byte as before. change_count is taken FIRST in a snapshot: a change during
     * the build then means one read too many, never one too few. */
    bool panel_fields;
    uint32_t change_count;
    hub_api_panel_t panel;
    hub_api_querier_t querier;
    uint16_t encoder_ended;
    uint32_t encoder_late[HUB_API_STREAMS_ALL];

    /* Added 2026-11-04 (control-api.md "The hall's own pair: the profile's [line_out]", contract/p4-ctl-line-out):
     * hall_fields true (the hub, always) = status.profile.line_out at the very end of status.profile (after
     * auracast_layout), the live profile's [line_out] as this card plays it (from profile; nothing new to read); false
     * (a fake of before) = no such field, the JSON byte for byte as before. */
    bool hall_fields;

    /* Scratch for the answers, not part of the snapshot: GET /profiles, and GET /profiles/<name> or (a union: one
     * request at a time) GET /listeners' answer, about 12 KB, which hub->listeners fills, or a caption_upload
     * chunk's decoded data (2026-10-29). */
    hub_storage_profile_info_t files[CONSOLE_PROFILES_MAX];
    union {
        char file[HUB_STORAGE_PROFILE_MAX_BYTES + 1];
        hub_api_lsn_answer_t lsn;
        uint8_t cc_data[HUB_API_CC_CHUNK_MAX];
    };
    /* ... and POST now_playing's parsed report (added 2026-10-02; about 560 bytes, kept off the stack). */
    hub_api_np_report_t np_report;
    /* ... and a caption action's parsed fields (added 2026-10-29; about 560 bytes; data points into cc_data). */
    hub_api_cc_req_t cc_req;
} console_snapshot_t;

/**
 * The hub as the console reaches it; the index arguments are profile indices 0..3, channels 0-based.
 *
 * `act` carries out every action (hub_ctl_do(): its field checks, guards, texts and journal entry,
 * with who asks). The per-action members before it are the interface of 2026-09-27, still read
 * when `act` is NULL (fakes written for it): console_api then calls them without guards or texts and
 * journals the request itself.
 */
typedef struct {
    void (*snapshot)(console_snapshot_t *out);
    hub_api_err_t (*set_on_air)(bool on);
    hub_api_err_t (*set_show_mode)(bool on);
    hub_api_err_t (*routing_test)(bool on);
    hub_api_err_t (*monitor_select)(int usb_channel);
    hub_api_err_t (*monitor_select_broadcast)(int index);
    hub_api_err_t (*monitor_set_volume)(int volume);
    hub_api_err_t (*set_route)(int index, int ch, int ch2, bool confirmed);
    hub_api_err_t (*reset_routes)(int index, bool confirmed);
    hub_api_err_t (*apply_suggestion)(int index, bool confirmed);
    hub_api_err_t (*dismiss_finding)(int index);
    hub_api_err_t (*reload)(bool confirmed, char *err, size_t len);
    /**
     * One journal line for a change request that never reached `act` (a field that is not a number,
     * an unknown action), or for every request when `act` is NULL (docs/control-api.md "Journal").
     */
    void (*journal)(const char *line);

    /* Added 2026-09-28. */
    /** hub_ctl_do(): res is filled in every case; returns res->err. */
    hub_api_err_t (*act)(const hub_api_who_t *who, const hub_api_req_t *rq, console_result_t *res);
    /** hub_ctl_profile_list(); NULL = no profile library (NOT_SUPPORTED, features.profiles false). */
    hub_api_err_t (*profile_list)(hub_storage_profile_info_t *out, int max, int *total);
    /** hub_ctl_profile_read(): the file NUL-terminated in buf (cap > HUB_STORAGE_PROFILE_MAX_BYTES). */
    hub_api_err_t (*profile_read)(const char *name, char *buf, size_t cap, size_t *len);

    /* Added 2026-09-29: this boot's log, hub_logtap's reading side (docs/storage.md "Log tap"). All
     * four NULL, or log_started() false: GET /log and /log.txt answer NOT_SUPPORTED and
     * info.features.log is false. */
    bool (*log_started)(void);
    uint32_t (*log_end_seq)(void);
    uint32_t (*log_tail_seq)(uint32_t n);
    bool (*log_read)(uint32_t *cursor, hub_logtap_line_t *out);

    /* Added 2026-10-07 (ADR-0023): GET /api/v1/laptop-input, hub_ctl_get_laptop_key() (it journals the read;
     * NOT_SUPPORTED while the hub takes no laptop frames). NULL: NOT_SUPPORTED. The key is answered to the
     * laptop cable, and over the LAN only once the transport says it checks the read as a change
     * (console_api_lan_key_checked()). */
    hub_api_err_t (*laptop_key)(const hub_api_who_t *who, hub_api_laptop_key_t *out);

    /* Added 2026-10-19 (ADR-0034): GET /api/v1/listeners, hub_ctl_get_listeners(stream, n, out) with stream (0 = all,
     * else 1..16) and n (0..HUB_API_LSN_LIST_MAX) as hub_api_lsn_query() returned them and out the snapshot's
     * scratch. HUB_API_ERR_NOT_SUPPORTED (a build without phone streams) answers 501. NULL: NOT_FOUND, as a hub
     * before this addition. */
    hub_api_err_t (*listeners)(int stream, unsigned n, hub_api_lsn_answer_t *out);

    /* Added 2026-10-26 (the bench's control API load test, show-ready step 4 part A; control-api.md "How fresh the
     * answers are"): the answer cache of GET status and info, hub_ctl_answer_cached(id, build, ctx, out, cap,
     * status). console_api hands it the whole answer line's build; a copy is the bytes of an earlier build. NULL:
     * every answer is built, as before. */
    size_t (*cached)(hub_api_cache_id_t id, hub_api_cache_build_fn build, void *ctx, char *out, size_t cap,
                     int *status);
    /* Added 2026-10-26: where the live profile came from (hub_ctl_get_profile_source(): a file name or "default"),
     * so GET /profiles needs no status snapshot. NULL: from the snapshot, as before. */
    void (*profile_source)(char *out, size_t cap);
} console_hub_t;

/**
 * Where console_api_answer_to() sends an answer, in pieces and in order (added 2026-09-29).
 * `write` returns false when nobody reads any more: the rest of the answer is dropped.
 */
typedef struct {
    bool (*write)(void *arg, const char *data, size_t len);
    void *arg;
} console_sink_t;

/* console_api_answer_to()'s smallest buffer: one log line at its longest, escaped, fits with room. */
#define CONSOLE_STREAM_MIN 4096

/** Who asks on the laptop cable: {HUB_API_FROM_CABLE, "hubctl", NULL}. */
extern const hub_api_who_t CONSOLE_WHO_CABLE;

/**
 * Answer one request line from `who`: the whole answer {"status": N, "body": ...} (no newline) into
 * out. `line` is parsed in place; `snap` is scratch space the caller keeps off its stack (one per
 * caller: it also holds a profile file while its answer is written).
 * @param who  passed to hub->act, and the start of console_api's own journal lines
 * @param cap  bytes of out; an answer that does not fit becomes a short BUSY answer
 * @return the HTTP status of the answer
 */
int console_api_answer_as(const console_hub_t *hub, const hub_api_who_t *who, console_snapshot_t *snap, char *line,
                          char *out, size_t cap);

/** console_api_answer_as() for the laptop cable (CONSOLE_WHO_CABLE). */
int console_api_answer(const console_hub_t *hub, console_snapshot_t *snap, char *line, char *out, size_t cap);

/*
 * The log answers can be far larger than a buffer: GET /log?n=1000 about 350 KB of JSON, /log.txt
 * the whole boot (about 550 KB with the default tap). console_api_answer_as() puts the newest lines
 * that fit into `out` (log.txt then starts with a "# N earlier line(s) left out" line);
 * console_api_answer_to() sends all of them in the cable's line, console_api_answer_body_to() as the
 * HTTP body alone.
 *
 * GET /api/v1/listeners (2026-10-19) is the same kind: n = 200 phones are about 75 KB. The sinks get every
 * phone asked for; console_api_answer_as() lists the first phones that fit `out` and counts the rest in `more`
 * (`listed` + `more` still adds up to the kept phones; `listed` <= n).
 */

/**
 * console_api_answer_as(), with the answer line going to `sink` in pieces instead of staying in a
 * buffer (added 2026-09-29): the log answers whole, in pieces of at most cap - 1 bytes, as the hub
 * reads its log; every other answer in one piece, as console_api_answer_as() writes it into buf.
 * No newline at the end. `buf` is scratch of cap >= CONSOLE_STREAM_MIN bytes.
 * @return the HTTP status of the answer
 */
int console_api_answer_to(const console_hub_t *hub, const hub_api_who_t *who, console_snapshot_t *snap, char *line,
                          char *buf, size_t cap, const console_sink_t *sink);

/**
 * Where console_api_answer_body_to() sends an answer, for a transport that frames it itself (HTTP;
 * added 2026-09-30). `begin` is called once, before the first byte: the HTTP status, and whether the
 * body is plain text (GET /log.txt and GET /profiles/<name> when they succeed: the text as it is, not
 * a JSON string) or JSON (everything else, errors included). `write` then gets the body alone, in
 * order. Either returns false when nobody reads any more: the rest of the answer is dropped.
 */
typedef struct {
    bool (*begin)(void *arg, int status, bool text);
    bool (*write)(void *arg, const char *data, size_t len);
    void *arg;
} console_body_sink_t;

/**
 * console_api_answer_as() for a transport that sends the body itself (hub_web: the status line and
 * headers from `begin`, then httpd_resp_send_chunk() per piece; added 2026-09-30): no
 * {"status":...,"body":...} line around the body. The log answers go out whole, in pieces of at most
 * cap - 1 bytes, as the hub reads its log (GET /log?n=1000 about 350 KB of JSON, /log.txt about
 * 550 KB of text); a profile file in one piece of up to HUB_STORAGE_PROFILE_MAX_BYTES, from `snap`;
 * every other answer in one piece, the JSON console_api_answer_as() puts after "body":.
 * `buf` is scratch of cap >= CONSOLE_STREAM_MIN bytes (less: 503 BUSY).
 * @return the HTTP status of the answer (what `begin` got)
 */
int console_api_answer_body_to(const console_hub_t *hub, const hub_api_who_t *who, console_snapshot_t *snap,
                               char *line, char *buf, size_t cap, const console_body_sink_t *sink);

/* The longest status.now_playing JSON, with its NUL: every text at its byte limit, each byte escaped
 * where JSON must (a quote or backslash: 2 bytes), the numbers at their largest. */
#define CONSOLE_NOW_PLAYING_JSON_MAX 2560

/* The longest status JSON (added 2026-10-07, ADR-0020's sixteen versions): the 16-channel card, twelve phone-only
 * streams and four broadcasts with every text at its byte limit and escaped, status.audio and status.load at their
 * largest (2026-10-08), status.listeners (2026-10-19), the Auracast chain's fields with six slots a board
 * (2026-10-24: 28672 before), status.network (2026-10-26) and the largest now_playing (about 29.3 KB;
 * test_api_status_largest_sixteen). An
 * answer buffer of CONSOLE_STATUS_JSON_MAX + CONSOLE_ANSWER_OVERHEAD bytes holds any status; a smaller one answers
 * such a status 503 BUSY. hub_console's and hub_web's 32 KB answers still hold it with an event's now_playing
 * (hub_web.c's static asserts).
 * status.captions (2026-10-29) with eight lists at their largest: a show's texts and labels (not escaped) stay inside
 * it with the largest now_playing (26.1 KB + 2.5 KB; test_api_captions_largest); only with every text and label all
 * quotes as well is the status 29.8 KB + now_playing = 32.3 KB: inside the 32 KB answers of the cable and hub_web,
 * not inside hub_web's event tick (which adds a second now_playing). Raising this needs hub_web's answer first.
 * Each version's role and the film's original_lang (2026-10-29) add 662 bytes at most: the largest 16-version status
 * with every text escaped (27.7 KB) stays inside it with the largest now_playing written (1.5 KB), no longer with
 * CONSOLE_NOW_PLAYING_JSON_MAX's room; a show's texts with eight caption lists, 26.8 KB + 2.5 KB, as before.
 * The stereo fields and the line out (2026-11-02) add 1.7 KB at most, so the constant is now the largest 16-version
 * status WITHOUT a now_playing (29386 bytes as an answer line, every text escaped; 4 broadcasts + 12 phone streams,
 * all SHOW_MAX_BROADCASTS and SHOW_MAX_PHONE_STREAMS_ALL there are). What the buffers hold, measured by
 * test_api_status_largest_sixteen and test_api_captions_largest against the 32 KB answers of the cable and hub_web:
 * that status + the largest now_playing written (1509 bytes) = 30.9 KB, and hub_web's event tick (a second copy, its
 * prefixes) 32.5 KB; a show's texts with eight caption lists 28.4 KB, + CONSOLE_NOW_PLAYING_JSON_MAX's room = 30.9 KB.
 * Only with every name, text and caption label made entirely of quotes: 32.1 KB, + now_playing = 33.6 KB, which does
 * not fit and answers 503 BUSY (no show's texts are all quotes; raising the buffers needs hub_web's answer first).
 * The panel's fields (2026-11-03) add 960 bytes at most: 448 for panel, change_count, querier (its 63-byte line),
 * auracast_layout, encoder_ended and encoder_late, and 32 for each stream with a mono_reason ("no_link_channel"), 512
 * on all sixteen. The constant (29696 before) is now the largest 16-version status with every text escaped and AT MOST
 * FOUR streams with a mono_reason (29962 bytes as an answer line); it cannot cover all sixteen (30346 bytes) because
 * hub_web's event buffer (hub_web.c's static assert: the constant + CONSOLE_NOW_PLAYING_JSON_MAX + its prefixes within
 * WEB_ANSWER_MAX) caps it at 30157. What the 32 KB answers hold (test_api_status_largest_sixteen,
 * test_api_captions_largest): the largest status with all sixteen reasons + the largest now_playing written = 31.9 KB,
 * inside; hub_web's event tick of it 33.4 KB (32.5 KB before the panel), 503 BUSY for that tick, only with every name
 * made of quotes; a show's texts with eight caption lists and all sixteen reasons 29.3 KB, its event tick 32.4 KB,
 * inside. With every caption label made of quotes as well, and all sixteen reasons, the status alone is above 32 KB and
 * answers 503 BUSY on the cable too (no show's texts are all quotes).
 * The hall's own pair (2026-11-04, status.profile.line_out) adds 108 bytes at most (source "stream", stream 16,
 * level_db null). The constant (29952 before) still covers the largest 16-version status with every text escaped and at
 * most four mono_reasons: 30070 bytes as an answer line, below 30080 + CONSOLE_ANSWER_OVERHEAD; hub_web's event buffer
 * holds it (30080 + 2560 + 26 + 21 + 4 = 32691 of 32768, test_api_status_largest_sixteen checks it too, 30157 the most).
 * Measured: all sixteen reasons 30454 bytes + the largest now_playing written = 31963, inside the 32 KB answers; its
 * event tick 33536 (503 BUSY, only with every name made of quotes); a show's texts with eight caption lists and all
 * sixteen reasons 29446, the card lost in a film (those and the largest now_playing) 30970, its event tick 32543,
 * inside. With every caption label made of quotes as well, four reasons now answer 503 BUSY on the cable too (32814
 * bytes; none: 32686 bytes, inside).
 * status.audio.stall.alarm (2026-11-05, control-api.md "When the line is an alarm") adds 22 bytes at most: ,"alarm":false
 * (14) and the note "slow for a moment ...; the output buffers covered it" that comes with it, 8 bytes longer than the
 * BEHIND line. The constant stays: the largest with at most four mono_reasons is 30092 bytes as an answer line, below
 * 30080 + CONSOLE_ANSWER_OVERHEAD (30102, 10 to spare). Measured: all sixteen reasons 30476 + now_playing 1509 = 31985,
 * inside; its event tick 33558 (503 BUSY, every name made of quotes); a show's texts with eight caption lists 29468; the
 * card lost in a film 30992, its event tick 32565, inside (203 to spare); every caption label made of quotes, four
 * reasons 32836 (503 BUSY), none 32708, inside. */
#define CONSOLE_STATUS_JSON_MAX 30080

/**
 * status.now_playing's JSON alone, as console_api writes it at the end of the status: the data of the
 * event stream's `event: now_playing` (control-api.md "Events, RAM and the journal"; added 2026-10-02).
 * `have` and `v` as hub_ctl_get_now_playing() gives them: the object when have is true, else `null`.
 * @param cap  bytes of out; CONSOLE_NOW_PLAYING_JSON_MAX always holds it
 * @return the length written (NUL-terminated), or 0 with out "" when it did not fit
 */
size_t console_api_now_playing_json(bool have, const hub_api_np_view_t *v, char *out, size_t cap);

/**
 * GET /api/v1/laptop-input over the LAN (added 2026-10-07, ADR-0023): the key of the laptop's frames is read
 * with the rules of a change (control-api.md "The key"). A transport that checks that request as a change
 * before it reaches console_api (X-Hub-Client, the PIN or the open LAN: hub_web) calls this once with true;
 * until then a LAN read answers NOT_SUPPORTED and only the laptop cable gets the key. Any task.
 */
void console_api_lan_key_checked(bool checked);

#ifdef __cplusplus
}
#endif
