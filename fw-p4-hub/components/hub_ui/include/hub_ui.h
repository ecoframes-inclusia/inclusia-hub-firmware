/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_ui - touchscreen settings and monitoring UI on the Waveshare DSI display (study pp.22-24),
 * docs/ui.md. Runs on core 1 at low priority; the audio path never depends on it. The look comes
 * from a theme (CONFIG_HUB_UI_THEME at start, switchable on the screen's setup pages).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "hub_api.h"
#include "show_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * One broadcast's routing-check finding as the screen shows it (routing check, ADR-0010,
 * docs/decisions/0010-routing-check-suggests-only.md; hub_app fills it from hub_ctl_get_findings(), hub_api_finding_kind_name() and
 * hub_api_finding_text()). A finding is a suggestion for the operator: the screen applies it only
 * after a tap, with the same confirmation as any route change.
 */
typedef struct {
    bool active;       /* a finding the operator has not dismissed; false = nothing to show */
    int8_t sug_ch;     /* suggested route: USB channel (0-based), -1 = none (the operator chooses) */
    int8_t sug_ch2;    /* second channel of a suggested mono mix, or -1 */
    char kind[20];     /* "SILENT", "DUPLICATE", "PAIR_UNMIXED", "PAIR_SPLIT", ... */
    char text[192];    /* the sentence, e.g. "Cinema INT plays USB 1, one half of the stereo pair USB
                          1+2. Suggested: USB 1+2 (mono mix)." */
} hub_ui_finding_t;

/*
 * Local listening on the P4 speaker as the hub reports it (hub_app fills it from
 * hub_ctl_get_monitor()). Added 2026-09-27 (contract/ui-ops-monitor-volume).
 */
typedef struct {
    bool ready;        /* the speaker output is there (monitor_out started; false without it) */
    int8_t channel;    /* raw USB channel heard (0-based), -1 = none */
    int8_t broadcast;  /* broadcast heard (profile index), -1 = none */
    bool no_source;    /* the selection names nothing that plays (e.g. a broadcast the profile disables) */
    uint8_t volume;    /* speaker volume 0..100 */
} hub_ui_monitor_t;

/*
 * A request from another front end that waits for a tap on the hub (ADR-0006, docs/control-api.md
 * "Hub confirmation"; hub_app fills it from hub_ctl_get_status().pending). Added 2026-09-28
 * (contract/ui-ops-pending).
 */
typedef struct {
    uint32_t id;         /* 0 = none waits */
    uint32_t expires_ms; /* ms left before it expires by itself (60 s at first) */
    char what[48];       /* what it asks, e.g. "Leave show mode" */
    char who[96];        /* who asks, e.g. "cable hubctl", "lan 192.168.50.20 op-app/0.2" */
} hub_ui_pending_t;

/*
 * The microSD card as the hub reports it (hub_app fills it from hub_ctl_get_card(); docs/control-api.md
 * "The microSD card"). Added 2026-10-01 (contract/ui-ops-card-direct).
 */
typedef struct {
    bool mounted;   /* a card is mounted and read; false: no card, or one the hub cannot read */
    bool read_only; /* it failed a write this boot: nothing more is saved on it until the next start
                       (never true while mounted is false) */
} hub_ui_card_t;

/*
 * The direct-copies setting (ADR-0014; hub_app fills it field by field from hub_ctl_get_direct_setting(),
 * a hub_api_direct_setting_t with the same fields; docs/control-api.md "The setting: info.direct"):
 * what the hub works with, read from control.ini [direct] at start. Fixed per boot. Added 2026-10-01
 * (contract/ui-ops-card-direct).
 */
#define HUB_UI_DIRECT_KEYS 3 /* key 0 on, 1 max_copies, 2 frames (hub_api_direct_key()) */

typedef struct {
    bool on;                         /* the hub sends direct copies (the setting, not whether they run now) */
    uint16_t max_copies;             /* the most phones with a copy at once; never 0 */
    uint8_t frames;                  /* 20 ms frames per packet at most; never 0 */
    uint8_t src[HUB_UI_DIRECT_KEYS]; /* per key: 0 the build's default, 1 control.ini, 2 invalid (the
                                        file's value was refused: the build's default is used) */
    int line[HUB_UI_DIRECT_KEYS];    /* the control.ini line of a control.ini or invalid value, else 0
                                        (also 0 when the whole file was refused) */
} hub_ui_direct_setting_t;

/*
 * The film audio plan (ADR-0025) and where each phone stream's sound comes from (ADR-0023, plan B), as the
 * hub reports it: hub_app fills it from hub_ctl_get_plan() (a hub_ctl_plan_t: plan, laptop, stream[]);
 * docs/control-api.md "Film audio plan and laptop-encoded streams". Added 2026-10-07 (contract/ui-ops-plan).
 * Fields may be added at the end.
 */
#define HUB_UI_STREAMS 16 /* the hub's phone streams: 0..3 the broadcasts' (streams 1..4), 4..15 the phone-only
                             streams [phone.1..12] (streams 5..16) */

typedef struct {
    hub_api_plan_t plan;     /* status.plan: streams sent, how many by the hub, the laptop or quiet, the hub's
                                bitrate and why, the laptop's state */
    hub_api_laptop_t laptop; /* status.multicast.laptop: present, placed, hub_overload, quiet_streams, ... */
    uint8_t known;           /* how many entries of src[] the hub reports, in stream order (hub_ctl today:
                                HUB_API_STREAMS, 8); the screen treats the others as unknown */
    hub_api_stream_src_t src[HUB_UI_STREAMS]; /* each stream's source (off, hub, laptop, none = quiet) and health */
    /* Added 2026-11-02 (contract/ui-ops-redesign): hub_ctl_plan_t's card: the encoder card's share of the plan and the
     * airtime guard (air_permille, air_over). All 0 from an adapter that does not copy it. */
    hub_api_plan_card_t card;
} hub_ui_plan_t;

/*
 * Captions and audio description text on phones (ADR-0026, ADR-0039), as the hub reports them: hub_app copies the
 * fields of the same names from hub_ctl_get_captions() (a hub_ctl_captions_t; docs/control-api.md "Captions on phones").
 * Added 2026-11-02 (contract/ui-ops-redesign). Fields may be added at the end.
 */
typedef struct {
    bool used;                            /* a list, or a live session */
    uint8_t kind;                         /* hub_api_cc_kind_t */
    char lang[4];                         /* e.g. "ell" */
    char label[HUB_API_CC_LABEL_MAX + 1]; /* the menu label, e.g. "Greek SDH" */
    uint8_t air;                          /* 0 waiting, 1 on_air (hub_api_cc_air_name()) */
    bool plays;                           /* its film is the film the timeline follows */
} hub_ui_caption_session_t;

typedef struct {
    bool accepts; /* this build sends captions; false: nothing else here is set */
    bool on_air;  /* the phone streams send caption sessions now */
    hub_ui_caption_session_t session[HUB_API_CC_SESSIONS]; /* index = session - 1 */
} hub_ui_captions_t;

#define HUB_UI_TEXT_LINE 72 /* the bytes of a line get_querier_line and get_profile_source write, with the terminator */

/* Operator actions: hub_app's one-line adapters to hub_ctl (fw-p4-hub/components/hub_ctl/include/
 * hub_ctl.h). The UI has no other way to change state; its show-mode rules are in ui_actions.c. */
typedef struct {
    void (*set_on_air)(bool on_air);
    void (*set_show_mode)(bool show);
    void (*routing_test)(bool on);               /* identification tones on every output */
    void (*monitor_select)(int usb_channel);     /* -1 = off; local listening on the P4 speaker */
    bool (*reload_profile)(char *err, size_t len);
    void (*get_profile)(show_profile_t *out);
    /* ---- router-mix (ADR-0009), added 2026-09-26 (contract/ui-ops-route). Either may be NULL
     * while hub_app does not wire them (p4-ctl's route command): the UI then shows the profile's
     * routes and cannot change them. ---- */
    /* Feed broadcast `index` (0..SHOW_MAX_BROADCASTS-1, profile order) from USB channel `ch`
     * (0-based), or from the mono mix (ch + ch2) / 2 when ch2 >= 0 (ch2 != ch); ch < 0 = silence.
     * Allowed on air (a 20 ms crossfade, listeners stay connected; the UI asks the operator to
     * confirm first), refused in show mode and for a channel the USB build does not have. The
     * latest request wins. Live only: a restart or a profile reload brings back the profile's
     * routes. Returns false if refused. */
    bool (*set_route)(int index, int ch, int ch2);
    /* The route broadcast `index` plays now: *ch = -1 for silence, *ch2 = -1 without a mix. */
    void (*get_route)(int index, int *ch, int *ch2);
    /* ---- routing check and profile routes, added 2026-09-26 (contract/ui-ops-route); each may be
     * NULL: the screen then shows no findings / no "profile routes" button. ---- */
    /* Broadcast `index`'s finding (hub_ctl_get_findings(); none until the routing check runs). */
    void (*get_finding)(int index, hub_ui_finding_t *out);
    /* Apply broadcast `index`'s suggested route (hub_ctl_apply_suggestion(index, true): the screen has
     * confirmed on air first). Refused in show mode or without a suggestion. */
    bool (*apply_suggestion)(int index);
    /* Hide broadcast `index`'s finding while it and the routing stay the same (hub_ctl_dismiss_finding;
     * allowed in every state). */
    void (*dismiss_finding)(int index);
    /* Back to the profile's routes for every broadcast (hub_ctl_reset_routes(-1, true): the screen has
     * confirmed on air first). Refused in show mode. */
    bool (*reset_routes)(void);
    /* ---- local listening to a broadcast (ADR-0009 point 4), added 2026-09-27
     * (contract/ui-ops-monitor). May be NULL: the screen then offers the USB channels only. ---- */
    /* Hear broadcast `index` (0..SHOW_MAX_BROADCASTS-1, profile order) on the P4 speaker as its
     * listeners hear it: after its route, the mono mix of a pair and the routing test's beeps
     * (hub_ctl_monitor_select_broadcast(); it follows the broadcast through a route change or a
     * profile reload). -1 = off. One source at a time: it replaces the USB channel of
     * monitor_select(), and monitor_select() replaces it (monitor_select(-1) = off for both). The
     * screen does not call it in show mode, like monitor_select. */
    void (*monitor_select_broadcast)(int index);
    /* ---- local listening volume and state (p4-monout, ADR-0009 point 4), added 2026-09-27
     * (contract/ui-ops-monitor-volume). Each may be NULL: without monitor_set_volume the screen has
     * no volume control; without get_monitor it shows what the operator last chose on it. ---- */
    /* Speaker volume 0..100 (hub_ctl_monitor_set_volume()). Allowed in every state, show mode
     * included, like the brightness: it never touches a broadcast. */
    void (*monitor_set_volume)(int volume);
    /* What local listening plays now, and the volume (hub_ctl_get_monitor()); any front end (the
     * screen, op-app, the console) may have chosen it. */
    void (*get_monitor)(hub_ui_monitor_t *out);
    /* ---- hub confirmation (ADR-0006), added 2026-09-28 (contract/ui-ops-pending). Wire both or
     * neither; while NULL the screen shows no dialog and every such request expires after 60 s. ---- */
    /* The request that waits for a tap on the hub: out->id 0 = none (hub_ctl_get_status().pending). */
    void (*get_pending)(hub_ui_pending_t *out);
    /* The operator's answer to request `id` (hub_ctl_answer_pending(id, confirm)): confirm carries it
     * out as if the touchscreen had asked, decline refuses it. Allowed in every state, show mode
     * included (leaving show mode is what waits). False when `id` no longer waits (NOT_FOUND:
     * answered elsewhere or expired): nothing was done. */
    bool (*answer_pending)(uint32_t id, bool confirm);
    /* ---- the microSD card and the direct-copies setting, added 2026-10-01
     * (contract/ui-ops-card-direct). Each may be NULL: the screen then shows nothing of it. ---- */
    /* The card now (hub_ctl_get_card()): mounted, and read-only after a failed write. */
    void (*get_card)(hub_ui_card_t *out);
    /* The direct-copies setting and where each value came from (hub_ctl_get_direct_setting()). */
    void (*get_direct_setting)(hub_ui_direct_setting_t *out);
    /* ---- now playing (ADR-0017), added 2026-10-02 (contract/ui-ops-now-playing). May be NULL: the
     * screen then shows no now-playing strip. ---- */
    /* status.now_playing now (hub_ctl_get_now_playing(); docs/control-api.md "Now playing"): the Show
     * Player's last report with its position and countdown moved on by the hub's clock, its sender, age
     * and staleness. false when no report is held (none since the start, or after state=off): the
     * screen shows nothing about a film. hub_app passes hub_ctl's view as it is (the same type). The
     * screen calls it from its one task, 5 times a second, and every 40 ms while a film runs (the
     * timecode's frames). */
    bool (*get_now_playing)(hub_api_np_view_t *out);
    /* ---- phone-only streams (ADR-0019), added 2026-10-05 (contract/ui-ops-phone-streams). May be
     * NULL: the screen then shows the live profile's phone-only streams ([phone.1..4]) and their meters,
     * but not whether the phones get them or who listens. ---- */
    /* What the hub knows of the live profile's phone-only streams now (hub_ctl_get_phone_streams();
     * docs/control-api.md "Phone-only streams"): per [phone.N] its air (off, waiting, on_air), the phones
     * with a direct copy, the RTP packets sent and the send errors. false: the live profile has none in
     * use (out is still filled, all off). hub_app passes hub_ctl's answer as it is (the same type). The
     * screen calls it from its one task, once a second. */
    bool (*get_phone_streams)(hub_api_phone_live_t out[SHOW_MAX_PHONE_STREAMS]);
    /* ---- the film audio plan (ADR-0025, ADR-0023), added 2026-10-07 (contract/ui-ops-plan). May be NULL:
     * the screen then lists the live profile's enabled streams, without their source or the plan line. ---- */
    /* The plan now (hub_ctl_get_plan(); docs/control-api.md "status.plan", "Each phone stream's source and
     * health", "status.multicast.laptop"): how many phone streams are sent and from where, the hub's bitrate and
     * why, and each stream's source and health. hub_app copies hub_ctl's plan and laptop as they are and its
     * stream[] into src[] with known = HUB_API_STREAMS. The screen calls it from its one task, once a second. */
    void (*get_plan)(hub_ui_plan_t *out);
    /* ---- the touchscreen redesign's data (its PHONES, AURACAST, FILM and SYSTEM pages), added 2026-11-02
     * (contract/ui-ops-redesign). Each may be NULL: the screen then shows nothing of it. Each is a pass-through of a
     * hub_ctl getter that exists; hub_app passes hub_ctl's answer as it is (the same type), except get_captions. The Inclusia
     * theme calls them from its one task (ui_ov.c), once a second, and never while dark. ---- */
    /* get_phone_streams for all twelve phone-only streams, [phone.1..12], the hub's streams 5..16
     * (hub_ctl_get_phone_streams_all(); control-api.md "Phone-only streams"): each one's air, phones with a direct
     * copy, RTP packets and send errors. false: the live profile has none in use (out is still filled, all off). */
    bool (*get_phone_streams_all)(hub_api_phone_live_t out[SHOW_MAX_PHONE_STREAMS_ALL]);
    /* status.listeners (hub_ctl_get_listeners_summary(); ADR-0034): the phones listening in total, by way (direct,
     * multicast), who left or fell silent, and the line in the hub's words. off, with zeros, while the hub takes no
     * reports. */
    void (*get_listeners_summary)(hub_api_lsn_summary_t *out);
    /* status.presentation (hub_ctl_get_presentation(); control-api.md "The Auracast chain"): the presentation time T
     * the hub applies, the P the phone streams announce, and each path's latency, delay and lateness (paths true). */
    void (*get_presentation)(hub_api_presentation_t *out);
    /* info.captions and status.captions (hub_ctl_get_captions()), the part the screen shows. hub_app copies the fields
     * by name: hub_ctl_captions_t is hub_ctl's own type, about 1 KB, so a static in the adapter, not on the stack. */
    void (*get_captions)(hub_ui_captions_t *out);
    /* status.network (hub_ctl_get_network()): how the hub takes its address, the address now (network byte order; 0 =
     * none) and its link. The line in the hub's words: hub_api_net_text(). */
    void (*get_network)(hub_api_net_t *out);
    /* The listeners per hub stream, what a column of the redesign's OVERVIEW and a row of its PHONES show
     * (hub_ctl_get_listeners(0, 0, ...): answer.view, written by stream number 1..16; ADR-0034): phones, by way, silent,
     * loss and lateness. false: the hub takes no reports now, or a build without them (out is then all 0). hub_ctl's answer
     * is about 12 KB: a static in the adapter, which copies only its view. */
    bool (*get_listeners_view)(hub_api_lsn_view_t *out);
    /* The IGMP querier in one line (hub_net_querier_get() and hub_net_querier_line(); ADR-0038), e.g. "querier: standby
     * (heard 192.168.1.1, 12 s ago)". size is HUB_UI_TEXT_LINE. */
    void (*get_querier_line)(char *out, size_t size);
    /* info.hub_id (hub_ctl_get_hub_id()): "inclusia-" and the hub P4's Ethernet MAC, the name the apps know this box by. */
    void (*get_hub_id)(char out[HUB_API_HUB_ID_MAX]);
    /* Where the live profile came from (hub_ctl_get_profile_source()): "profile.ini", a library name after profile_apply,
     * or "default" (the built-in profile). size is HUB_UI_TEXT_LINE, at least HUB_STORAGE_PROFILE_NAME_MAX + 1. */
    void (*get_profile_source)(char *out, size_t size);
} hub_ui_ops_t;

esp_err_t hub_ui_start(const hub_ui_ops_t *ops);

#ifdef __cplusplus
}
#endif