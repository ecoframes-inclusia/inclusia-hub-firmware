/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_ctl - the hub's operator actions and the live screening profile: the one front door.
 *
 * Every front end (the touchscreen today; the laptop console and the web API later) changes the hub
 * only through these functions, so the operating rules live in one place: the SETUP / ON AIR / SHOW
 * guards, live routes (ADR-0009), the routing check's findings, the profile reload with its on-air
 * guard and USB card check. The rules are docs/control-api.md; their pure logic is hub_api
 * (common/components/hub_api, host-tested). Contract
 * "hub-control-api". Seeded by p4-core as a move of hub_app's operator actions.
 *
 * Change rule: until v1 is frozen (end of W1) p4-ctl may still change these signatures. Front ends
 * therefore never store these functions in their own tables: they call them from their own adapters
 * (hub_app does so for hub_ui_ops_t), so a change such as a void action that now returns its guard's
 * result needs no edit outside hub_ctl and the callers that want the new result. After the freeze:
 * additive only, an existing function never changes its meaning.
 *
 * Who asks: the action functions below (hub_ctl_set_on_air() ... hub_ctl_dismiss_finding()) are the
 * touchscreen's. It asks the operator itself (a dialog, or the 2 s hold for STOP and for leaving show
 * mode) before it calls, so every call counts as confirmed unless it takes a `confirmed` argument.
 * The remote front ends (the laptop cable, the LAN) call hub_ctl_do() instead, which says who asks,
 * takes `confirm` for every action that has it, and asks the hub for leaving show mode (the hub
 * confirmation, control-api.md). The touchscreen's functions are hub_ctl_do() with who = touch.
 *
 * Threading:
 *  - hub_ctl_init() runs once, in hub_app's start sequence, before every other call below.
 *  - hub_ctl_start() runs once, after audio_hub_start() and hub_link_start() (end of stage 1).
 *  - The getters may be called from any task.
 *  - The actions may be called from any task (not from an ISR or the audio tasks); they take turns
 *    on hub_ctl's lock. hub_ctl_routing_test(true) can wait up to 250 ms for the audio engine;
 *    the profile reload reads the microSD card: never call them from a time-critical task.
 *
 * Journal: every action, accepted or refused, is one journal entry (hub_api_journal_text(): who asks,
 * the action, its fields, the result) in this boot's journal file on the card
 * (hub_storage_journal_line()) and, always, in the hub's log as "hub_ctl: journal: ..."
 * (docs/control-api.md "Journal").
 *
 * Routing check: hub_ctl's control task feeds router_check (router_check.h) with audio_hub's windows
 * and compares the evidence with the map that plays, twice a second; hub_ctl_get_findings() reports
 * the result per broadcast. Nothing here changes a route by itself.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "hub_api.h"
#include "hub_storage_types.h"
#include "router.h"
#include "show_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Take `initial` (validated, input_channels set) as the live profile; the live routes start as its
 * routes. Called once by hub_app before the audio path and any front end start; not thread safe.
 * Starts nothing and sends nothing.
 * @return ESP_OK, or ESP_ERR_NO_MEM when the lock cannot be created.
 */
esp_err_t hub_ctl_init(const show_profile_t *initial);

/**
 * Start hub_ctl's control task (the S31 state for the guards, state changes in the journal, and the
 * routing check once it is fed). Call once, after audio_hub_start() and hub_link_start(). Without it
 * every action still works; the state then follows START/STOP only.
 * @return ESP_OK, or ESP_ERR_NO_MEM when the task cannot be created.
 */
esp_err_t hub_ctl_start(void);

/** Copy of the live profile (as loaded: the live routes are hub_ctl_get_route()). Any task. */
void hub_ctl_get_profile(show_profile_t *out);

/**
 * The router map that plays: the live profile's placement (board A -> bus 0, board B -> bus 1,
 * slot 0/1 -> L/R) with each enabled broadcast fed by its live route; everything else silent; without
 * the routing-test tones. hub_app passes it to audio_hub_start(). Any task.
 */
void hub_ctl_get_routing_map(router_map_t *out);

/** SETUP, ON AIR or SHOW (docs/control-api.md "States"). Any task. */
hub_api_state_t hub_ctl_get_state(void);

/**
 * START (true) or STOP both S31s. Only raises a request for hub_link, whose manager task (core 0)
 * sends it within its period; returns at once. START is refused in show mode (HUB_API_ERR_SHOW_MODE).
 */
hub_api_err_t hub_ctl_set_on_air(bool on_air);

/**
 * Show mode on (true) or off: stored in the live profile, then the whole profile is pushed to both
 * S31s (hub_link re-handshakes every ready link and re-sends everything). Nothing happens when the
 * mode is already the asked one.
 */
hub_api_err_t hub_ctl_set_show_mode(bool show);

/**
 * Routing test (study p.23) on (true) or off: while on, each I2S output plays its identification
 * beeps (1..4) instead of the film. Turning it on waits until the audio engine no longer reads the
 * previous tones (audio_hub_map_settled(), at most 250 ms: HUB_API_ERR_BUSY otherwise); route changes
 * and reloads meanwhile keep the tones running. Refused in show mode.
 */
hub_api_err_t hub_ctl_routing_test(bool on);

/**
 * Local listening on the P4 speaker (monitor_out): raw USB channel 0..n-1 (on the 8-channel card one
 * half of a stereo pair), -1 = off. One source at a time: a channel replaces a broadcast selection,
 * and -1 stops whatever plays, a broadcast included (allowed in show mode). Returns at once.
 * HUB_API_ERR_BAD_ARG for a channel this USB build does not have, HUB_API_ERR_SHOW_MODE for a
 * channel in show mode, HUB_API_ERR_NOT_SUPPORTED without CONFIG_HUB_MONITOR_OUT.
 */
hub_api_err_t hub_ctl_monitor_select(int usb_channel);

/* ---- local listening to a broadcast, volume, status (p4-monout, ADR-0009 point 4), 2026-09-27 ---- */

/**
 * Listen to broadcast `index` (profile order) as it is sent: what its Auracast listeners hear (its
 * route, the mono mix of a pair, routing-test beeps), from audio_hub's local-output tap (at the
 * presentation time T while T is on, ADR-0015; monitor-out.md "Presentation time"); -1 = off.
 * Replaces a USB channel selection. After a profile reload the same broadcast keeps playing from its
 * new board and slot (off if the new profile disables it). Guards as hub_ctl_monitor_select();
 * HUB_API_ERR_BAD_ARG for a disabled broadcast.
 */
hub_api_err_t hub_ctl_monitor_select_broadcast(int index);

/** Speaker volume 0..100. Allowed in every state (it never touches a broadcast). */
hub_api_err_t hub_ctl_monitor_set_volume(int volume);

/** Local listening as monitor_out reports it, with the broadcast named by its profile index. */
typedef struct {
    bool ready;         /* the codec is there (monitor_out started); false without CONFIG_HUB_MONITOR_OUT */
    int channel;        /* raw USB channel listened to, -1 = none */
    int broadcast;      /* broadcast listened to (profile index), -1 = none */
    bool no_source;     /* the selection names nothing that plays (e.g. a feed channel without a broadcast) */
    int volume;         /* 0..100 */
    uint32_t dropped;   /* 5 ms blocks the playback task could not take */
    uint32_t underruns; /* playback blocks padded with silence */
} hub_ctl_monitor_t;

/** Any task. */
void hub_ctl_get_monitor(hub_ctl_monitor_t *out);

/**
 * Reload /sdcard/profile.ini and make it the live profile (docs/control-api.md "Profiles"):
 *  - refused (HUB_API_ERR_INVALID, reason in err) when the file is invalid, larger than 8192 bytes,
 *    or written for the other USB card (its input_channels is never overwritten); a file with a
 *    [routes.<n>ch] section for this hub's card is taken with those routes (show_profile_for_card(),
 *    since 2026-09-29; a change only in the other card's routes is never heard: no confirmation);
 *    HUB_API_ERR_NOT_FOUND when it is missing (since 2026-09-27; INVALID before);
 *    HUB_API_ERR_NO_CARD without a card (or when it failed), HUB_API_ERR_BUSY when the card is busy;
 *  - refused in show mode; on air, a change that is heard needs `confirmed` (HUB_API_ERR_CONFIRM_REQUIRED
 *    with the text to show in err);
 *  - the live routes go back to the profile's; the router map is republished (20 ms crossfade);
 *  - the profile is pushed to both S31s only when a key they use changed (Applies `bcast`/`all`, or
 *    the mode), so a routing-only change never restarts a broadcast. Multicast keeps the profile it
 *    started with.
 * Blocks on microSD file I/O. The live profile is unchanged unless it returns HUB_API_OK.
 */
hub_api_err_t hub_ctl_reload(bool confirmed, char *err, size_t len);

/** hub_ctl_reload(true, err, len) == HUB_API_OK: the touchscreen's reload (it asks first). */
bool hub_ctl_reload_profile(char *err, size_t len);

/**
 * Feed broadcast `index` (0..SHOW_MAX_BROADCASTS-1, profile order) from USB channel `ch`
 * (0-based), from the mono mix (ch + ch2) / 2 when ch2 >= 0, or silence when ch < 0 (ADR-0009).
 * Only the router changes (audio_hub_set_map, a 20 ms crossfade; the latest request wins): the S31s
 * are not touched, the broadcasts keep running. Two broadcasts may play the same channel. Live only:
 * a reload or a restart brings back the profile's routes (hub_ctl_reset_routes() too).
 * @return HUB_API_OK (also when nothing changes); HUB_API_ERR_BAD_ARG for a bad index, a disabled
 *         broadcast, a channel this USB build does not have or ch2 == ch; HUB_API_ERR_SHOW_MODE;
 *         HUB_API_ERR_CONFIRM_REQUIRED on air without `confirmed`.
 */
hub_api_err_t hub_ctl_set_route(int index, int ch, int ch2, bool confirmed);

/** The route broadcast `index` plays now: *ch = -1 for silence (and a disabled broadcast), *ch2 = -1 without a mix. */
void hub_ctl_get_route(int index, int *ch, int *ch2);

/** Back to the profile's routes: broadcast `index`, or all with -1. Guards as hub_ctl_set_route(). */
hub_api_err_t hub_ctl_reset_routes(int index, bool confirmed);

/** The routing check's finding per broadcast (kind HUB_API_FINDING_NONE = none), with dismissals. Any task. */
void hub_ctl_get_findings(hub_api_finding_t out[SHOW_MAX_BROADCASTS]);

/**
 * Apply broadcast `index`'s suggested route: hub_ctl_set_route() with its guards (the operator's tap;
 * nothing applies a suggestion by itself). HUB_API_ERR_NO_SUGGESTION without one. Journaled.
 */
hub_api_err_t hub_ctl_apply_suggestion(int index, bool confirmed);

/**
 * Dismiss broadcast `index`'s finding: it stays hidden while the finding and the routing stay the
 * same. Allowed in every state; HUB_API_ERR_NO_SUGGESTION without a finding. Journaled.
 */
hub_api_err_t hub_ctl_dismiss_finding(int index);

/* ==== Remote front ends: who asks, the profile library, the PIN, the status, the hub confirmation ====
 * Added 2026-09-27 (contract/hub-control-api-remote; control-api.md "Additions since v1"). */

/** What an action did, beyond its code: the fields of control-api.md's answers. */
typedef struct {
    hub_api_err_t err;       /* also the return value of hub_ctl_do() */
    char message[128];       /* the operator's sentence when err != OK (hub_api_err_text() unless something
                                more precise is known, e.g. show_profile's message for INVALID) */
    char confirm_text[256];  /* CONFIRM_REQUIRED: the question for the operator's dialog (256 since 2026-10-02:
                                HUB_API_SYNC_CONFIRM_TEXT is 136 characters; 128 cut it) */
    const char *field;       /* BAD_ARG: the field ("broadcast", "ch", "ch2", "channel", "volume", "name"), else NULL */
    int line;                /* INVALID: the line in the profile file, 0 = not one line */
    unsigned impact;         /* reload_profile, profile_apply: HUB_API_IMPACT_* (also with CONFIRM_REQUIRED) */
    unsigned restarts;       /* ... bit i: broadcast i restarts */
    uint32_t apply_id;       /* ... the push to the S31s it started (status.apply.id), 0 = none */
    hub_api_route_t route;   /* route, suggestion_apply (OK): what the broadcast plays now */
    uint32_t pending_id;     /* != 0: accepted, but waits for a tap on the hub (HTTP 202, `pending`) */
    uint32_t bytes;          /* profile_save (OK): the file's size */
    /* Added 2026-10-02 (now_playing, ADR-0017; control-api.md "Now playing"): */
    bool now_playing_changed; /* OK: the item, the state, the sender, ... changed: send `event: now_playing` and a
                                 status event now; false for a report that only moves the position (no event) */
    uint32_t retry_after_ms;  /* BUSY of now_playing (more than 2 reports a second from one sender) */
    /* Added 2026-10-05 (phone-only streams, ADR-0019; control-api.md "Phone-only streams"): */
    unsigned phone_changes;   /* reload_profile, profile_apply (also CONFIRM_REQUIRED): bit i = phone stream i
                                 changes (Applies `phone`, hub_api_profile_phone_changes()); `phone_changes` 1..4,
                                 written only when non-zero */
    const char *show_rule;    /* SHOW_MODE of reload_profile, profile_apply, profile_save in show mode (U16, names
                                 between films): which rule refused, hub_api_show_names_rule(): "names_only", "film",
                                 "sound" (`rule` in the answer); NULL for every other refusal. Since 2026-10-06 also
                                 set on a reload_profile or profile_apply taken in show mode (CONFIRM_REQUIRED and
                                 OK): the rule that let it through, hub_api_show_taken_rule(): "names" or "plan".
                                 FILM_PLAYING of a caption change (2026-10-07): "film" */
    /* Added 2026-10-07 (captions, ADR-0026; control-api.md "Captions on phones"): */
    bool cc_complete;         /* caption_upload: the list is complete and taken (else more chunks to come) */
    uint32_t cc_received;     /* ... bytes taken so far */
    uint8_t cc_session;       /* the completed list: its session, film, lang, kind, cues, pieces */
    uint32_t cc_film;
    char cc_lang[4];
    uint8_t cc_kind;          /* hub_api_cc_kind_t */
    uint32_t cc_cues;
    uint32_t cc_pieces;
    uint32_t cc_live_id;      /* caption_live: the live cue's number */
    /* Added 2026-10-24 (the Auracast chain; control-api.md "The Auracast chain"): */
    uint32_t latency_us;      /* auracast_latency (OK): the Auracast latency in use now (the estimate after us=0) */
    hub_api_path_source_t latency_source; /* ... HUB_API_PATH_ESTIMATE or HUB_API_PATH_MEASURED */
    bool stored;              /* auracast_latency, chan_map (OK): kit.ini holds the setting (false: no card, or the
                                 write failed; the setting holds until the next start) */
    uint8_t channels;         /* chan_map (OK): the Bluetooth data channels the map leaves in use */
    bool crowded;             /* chan_map (OK): channels < HUB_API_CHAN_GOOD */
    /* Added 2026-10-26 (the hub's address and restart; control-api.md "The hub's address and restart"). FILM_PLAYING
     * of both carries show_rule "film" or "sound". */
    hub_api_net_plan_t hub_addr; /* hub_address (OK): the way of the next start: mode, address, netmask, gateway,
                                    dhcp_wait (the answer's text: hub_api_hub_addr_saved_text()); restart (OK): the
                                    answer's next_start (the saved way, else this boot's) */
    uint32_t restart_in_ms;      /* restart (OK): the hub restarts this long after the answer (HUB_API_RESTART_DELAY_MS) */
} hub_ctl_result_t;

/**
 * Carry out one action of control-api.md for `who`, with the guards and the journal of the
 * touchscreen's functions above (they are this function with who = touch), and:
 *  - `rq->confirmed` counts for every action that takes `confirm` (STOP and the routing test too);
 *  - leaving show mode from the cable or the LAN is not done at once: it waits for a tap on the hub
 *    (HUB_API_OK with res->pending_id; hub_ctl_get_status() .pending; hub_ctl_answer_pending()),
 *    HUB_API_ERR_BUSY while another request waits;
 *  - profile_apply, profile_save, profile_delete: the library on the card (control-api.md "Profiles";
 *    hub_storage's errors mapped as docs/storage.md's table);
 *  - reload_profile and profile_apply report impact and restarts, also with CONFIRM_REQUIRED;
 *  - in show mode (2026-10-05, U16) reload_profile and profile_apply are taken when the file changes only
 *    names, languages and program info and nothing plays (hub_api_show_names_check(): the Show Player's
 *    report, the USB input silent 2 s, sampled twice a second by the control task), then confirmed as on
 *    air; profile_save between films the same way; else SHOW_MODE with res->show_rule; since 2026-10-06 also
 *    the film's audio plan (hub_api_profile_plan_only(): phone-only streams on or off, the plan keys), and a
 *    taken one reports res->show_rule "names" or "plan";
 *  - now_playing (2026-10-02): rq->np (hub_api_np_parse() of the fields; NULL: NOT_SUPPORTED) becomes the
 *    last report (hub_api_np_report(): BUSY with retry_after_ms beyond 2 a second per sender); allowed in
 *    every state; RAM only; journaled as as-run lines (starts, ends, state changes), never per request.
 * The PIN is the transport's to check first (hub_ctl_check_pin()). res is filled in every case.
 * Blocks like the touchscreen's function of the same action (card I/O for profiles; up to 250 ms for
 * the routing test). Any task but the audio tasks.
 * @return res->err
 */
hub_api_err_t hub_ctl_do(const hub_api_who_t *who, const hub_api_req_t *rq, hub_ctl_result_t *res);

/**
 * The profile library (GET /api/v1/profiles): the first `max` files of /sdcard/profiles by name,
 * *total = all of them. HUB_API_ERR_NO_CARD without a card (or when it failed), HUB_API_ERR_BUSY.
 */
hub_api_err_t hub_ctl_profile_list(hub_storage_profile_info_t *out, int max, int *total);

/**
 * A library file's text, or the live /sdcard/profile.ini for "profile.ini", NUL-terminated in buf
 * (cap >= HUB_STORAGE_PROFILE_MAX_BYTES + 1). BAD_ARG (a name that breaks the rule), NOT_FOUND,
 * INVALID (a file over 8192 bytes), NO_CARD, BUSY. The PIN is the transport's (it may hold a
 * broadcast code).
 */
hub_api_err_t hub_ctl_profile_read(const char *name, char *buf, size_t cap, size_t *len);

/**
 * Where the live profile came from (status.profile_source, GET /profiles live_source): "profile.ini",
 * a library name after profile_apply, or "default" (the built-in profile). Written to out (cap >=
 * HUB_STORAGE_PROFILE_NAME_MAX + 1).
 */
void hub_ctl_get_profile_source(char *out, size_t cap);

/**
 * hub_app, right after hub_ctl_init(): where the boot profile came from, "profile.ini" or "default".
 * Until it is called hub_ctl assumes "profile.ini" when the card was mounted at init, else "default".
 */
void hub_ctl_set_profile_source(const char *source);

/**
 * The hub has a PIN for the LAN (info.pin_set): CONFIG_HUB_CTL_PIN when set (6..12 digits), else
 * `pin` in /sdcard/control.ini (hub_storage_get_pin(); an invalid one counts as none).
 */
bool hub_ctl_pin_set(void);

/**
 * The PIN check of a request (control-api.md "Authentication": X-Hub-Pin on every change and on
 * reading a profile file). HUB_API_OK for the touchscreen and the cable (no PIN there); for the LAN
 * hub_api_pin_check() against the hub's PIN, with one lockout for all LAN clients. Wrong PINs and
 * lockouts are journaled with who asks; the PIN itself never is. r may be NULL.
 * With the control open to the LAN (hub_ctl_lan_open()) it is HUB_API_OK for the LAN too, whatever
 * `given` holds. Asked with given NULL (a transport's info.needs_pin) it has no side effect, open or
 * not: nothing counted, no journal line.
 */
hub_api_err_t hub_ctl_check_pin(const hub_api_who_t *who, const char *given, hub_api_pin_result_t *r);

/**
 * The control is open to the LAN without a PIN (info.lan_open; ADR-0013, control-api.md "Open to the
 * LAN"): CONFIG_HUB_CTL_LAN_OPEN, off by default. When on, no PIN is loaded
 * (hub_ctl_pin_set() is false), and hub_ctl_check_pin() passes for the LAN with no count, lockout or
 * journal line (hub_api_lan_pin_check()); the guards, show mode and the journal of every action (with
 * the client's address) stay as they are. Fixed per build. Added 2026-09-29.
 */
bool hub_ctl_lan_open(void);

#define HUB_CTL_BOARDS 2 /* S31 boards A and B (hub_link's links 0 and 1) */

/** The last profile push to the S31s (status.apply). */
typedef struct {
    uint32_t id;                            /* hub_link's push number (the boot profile is 1); 0 = none */
    char what[48];                          /* 'Profile "Cinema"', "Show mode on", "Show mode off" */
    uint32_t started_ms;                    /* ms since boot */
    uint32_t finished_ms;                   /* ms since boot when no board was waiting or sending; 0 before */
    const char *board[HUB_CTL_BOARDS];      /* "waiting", "sending", "done", "rejected" (hub_link_push_name()) */
} hub_ctl_apply_t;

/** A remote request that waits for a tap on the hub (status.pending), or the last one's result. */
typedef struct {
    uint32_t id;           /* 0 = none waits */
    hub_api_cmd_t cmd;     /* what waits: HUB_API_CMD_SHOW_MODE (leave show mode) */
    char what[48];         /* "Leave show mode": the touchscreen's dialog shows it */
    char who[96];          /* hub_api_who_text(), e.g. "cable hubctl", "lan 192.168.50.20 op-app/0.2" */
    uint32_t expires_ms;   /* ms left (60 s at first) */
} hub_ctl_pending_t;

/** What status shows that only hub_ctl knows (control-api.md "Status snapshot"). */
typedef struct {
    hub_api_state_t state;
    bool on_air;              /* status.on_air: the last START/STOP asked was START (true from boot) */
    bool routing_test;        /* tools.routing_test */
    bool check_running;       /* routing_check.running: the check got a window in the last 2.5 s */
    uint8_t check_windows;    /* routing_check.windows: 0..ROUTER_CHECK_HISTORY */
    char profile_source[HUB_STORAGE_PROFILE_NAME_MAX + 1];
    hub_ctl_apply_t apply;    /* apply.id 0 = null */
    hub_ctl_pending_t pending; /* pending.id 0 = null */
    uint32_t result_id;       /* pending_result.id: the last request that stopped waiting, 0 = null */
    const char *result;       /* pending_result.result: "confirmed", "declined" or "expired" */
} hub_ctl_status_t;

/** Any task. */
void hub_ctl_get_status(hub_ctl_status_t *out);

/**
 * The touchscreen's answer to the waiting request `id` (its dialog shows status.pending with Confirm
 * and Decline): confirm carries it out as if the touchscreen had asked. HUB_API_ERR_NOT_FOUND when
 * `id` no longer waits (answered, or expired after 60 s). Journaled.
 */
hub_api_err_t hub_ctl_answer_pending(uint32_t id, bool confirm);

/**
 * The venue details for info.venue (control-api.md "Venue details", ADR-0012; added 2026-09-29):
 * wifi_name, name, url and each one's source and control.ini line, as sdstore's
 * hub_storage_get_venue() read them from /sdcard/control.ini [venue] at mount (the defaults Cinema
 * Wi-Fi / EcoFrames / http://ecoframes.gr where it sets no valid value, and without a card). Fixed
 * per boot: no action changes them. The transport writes them with hub_api_venue_key() and
 * hub_api_venue_source_name(). Any task, never blocks.
 */
void hub_ctl_get_venue(hub_storage_venue_t *out);

/* ==== Phones listening (ADR-0014) and the card's state. Added 2026-09-30
 * (contract/hub-control-api-direct; control-api.md "Phones listening", "The microSD card"). ==== */

/**
 * The direct-copies setting for info.direct: on, max_copies and frames as the hub works with them
 * (sdstore's hub_storage_get_direct(), read from /sdcard/control.ini [direct] at mount, with this
 * build's defaults where the file sets no valid value: CONFIG_HUB_MCAST_DIRECT, _MAX_COPIES, _FRAMES;
 * hub_api_direct_resolve()), and each key's source and control.ini line. Fixed per boot: no action
 * changes it. The transport writes it with hub_api_direct_key() and hub_api_venue_source_name(). It is
 * the setting, not the state: hub_ctl_get_direct().on says whether copies are offered now. Any task,
 * never blocks.
 */
void hub_ctl_get_direct_setting(hub_api_direct_setting_t *out);

/**
 * The phones listening with a direct copy, for status.direct: p4-mcast's net_mcast_get_stats() (on,
 * port, copies now, per broadcast in profile order, peak, the cap, accepted, refused, refused for a full
 * hub, expired, send errors) with `full` from hub_api_direct_full(). All 0 while direct copies were never
 * on. One line for the operator: hub_api_direct_text(). Any task, never blocks but on the getters' lock (2026-10-26).
 */
void hub_ctl_get_direct(hub_api_direct_t *out);

/** The microSD card for status.microsd. */
typedef struct {
    bool mounted;   /* hub_storage_ready(): a card is mounted and read */
    bool read_only; /* it failed a write this boot (hub_storage_get_stats().card_read_only): nothing more is
                       written; profile_save, profile_delete and profile_apply answer NO_CARD with
                       HUB_API_CARD_READ_ONLY_TEXT. Never true while mounted is false. */
} hub_ctl_card_t;

/** Any task, never blocks. */
void hub_ctl_get_card(hub_ctl_card_t *out);

/**
 * The presentation time the hub applies now (ADR-0015), for status.presentation (added 2026-10-01):
 * presentation_ms = the T its paths are held to (audio_hub_get_presentation(): 0 = off, or refused for
 * memory; a reload's new T reaches audio_hub from the control task within half a second, 2026-10-02),
 * announced_ms = the P p4-mcast's phone streams announce (net_mcast_get_stats().presentation_ms, 0 = not
 * announced). The live profile's T, as the file
 * says, is hub_ctl_get_profile()'s presentation_ms (status.profile.presentation_ms). Any task, never
 * blocks but on the getters' lock (2026-10-26). Since 2026-10-24 (the Auracast chain) also each path's
 * figures (paths true): latency, its source (the
 * Auracast latency `measured` once auracast_latency or kit.ini set it; the local output's `reported` by
 * monitor_out), whether kit.ini holds it, delay, late, changing.
 */
void hub_ctl_get_presentation(hub_api_presentation_t *out);

/* ==== Now playing (ADR-0017). Added 2026-10-02 (contract/hub-control-api-now-playing; control-api.md
 * "Now playing"). The report itself is hub_ctl_do() with HUB_API_CMD_NOW_PLAYING. ==== */

/**
 * status.now_playing now: the Show Player's last report with its position moved on by the hub's clock
 * (hub_api_np_view()), its sender, age and staleness. false when no report is held (status.now_playing
 * absent: none since the start, or after state=off); out->changes and out->reports are set either way: an
 * event task sends `event: now_playing` when out->changes differs from the last one it sent (that also
 * covers going stale, which no request causes). hub_ctl's control task journals staleness twice a
 * second, and hands the film's title to net_mcast_set_title() when it changes (control-api.md "The film
 * title on phones", added 2026-10-02: nothing to call for the transports). RAM only. Any task, never
 * blocks but on hub_ctl's lock.
 */
bool hub_ctl_get_now_playing(hub_api_np_view_t *out);

/* ==== Phone-only streams (ADR-0019). Added 2026-10-05 (contract/hub-control-api-phone-streams;
 * control-api.md "Phone-only streams"). ==== */

/**
 * What the hub knows of the live profile's phone-only streams now, for status.phone_streams (air,
 * copies), status.multicast.phone_streams (packets, errors) and status.direct.per_phone_stream (copies).
 * false: the live profile has none in use (hub_api_phone_streams_in_use()): write none of those fields;
 * out is still filled (all off). Their profile keys are hub_ctl_get_profile()'s phone[] (group:
 * hub_api_phone_group()). From net_mcast_get_stats() since 2026-10-06 (p4-ctl/plan-live): air by
 * hub_api_phone_air() (phone_on, start_failed, running, link_up), copies, packets and errors per stream.
 * Any task, never blocks but on the getters' lock (2026-10-26), then hub_ctl's lock for the profile.
 */
bool hub_ctl_get_phone_streams(hub_api_phone_live_t out[SHOW_MAX_PHONE_STREAMS]);

/**
 * The same for all twelve phone-only streams ([phone.1..12], the hub's streams 5..16; added 2026-10-07): for the
 * status arrays' twelve entries on the 16-channel card or while a phone stream 5..12 is in use (control-api.md
 * "The profile's plan keys"), from net_mcast's 16-wide counters. false: none in use (no phone-stream fields).
 */
bool hub_ctl_get_phone_streams_all(hub_api_phone_live_t out[SHOW_MAX_PHONE_STREAMS_ALL]);

/* ==== The film audio plan and laptop-encoded streams (ADR-0023, ADR-0025). Added 2026-10-06
 * (contract/control-api-plan; control-api.md "Film audio plan and laptop-encoded streams"). ==== */

/**
 * info.laptop_input: the hub takes laptop-encoded frames now (p4-mcast's net_mcast_get_laptop_input() with the
 * input on: a CONFIG_HUB_MCAST_LAPTOP build whose phone streams run), its UDP port and K. accepts false: port
 * and hub_encode_max 0. Not secret. Any task, never blocks.
 */
void hub_ctl_get_laptop_input(hub_api_laptop_input_t *out);

/**
 * GET /api/v1/laptop-input: the key of the laptop's frames (32 hex digits), the port and K. The transport
 * checks first what a change needs (hub_ctl_check_pin(), X-Hub-Client), never logs the answer and sends it
 * with Cache-Control: no-store. HUB_API_ERR_NOT_SUPPORTED while the hub takes no laptop frames (out->key
 * ""). Every call is journaled ("<who> laptop_key -> OK"), the key never. Any task.
 */
hub_api_err_t hub_ctl_get_laptop_key(const hub_api_who_t *who, hub_api_laptop_key_t *out);

/** The plan as status shows it. */
typedef struct {
    hub_api_plan_t plan;                          /* status.plan (its text: hub_api_plan_text()) */
    hub_api_laptop_t laptop;                      /* status.multicast.laptop */
    hub_api_stream_src_t stream[HUB_API_STREAMS]; /* source and health: 0..3 status.multicast.streams[i], 4..
                                                     status.multicast.phone_streams[i - 4] */
    /* Added 2026-10-07 (ADR-0020's sixteen versions): every stream, 0..3 the broadcasts', 4..15 [phone.1..12]
     * (status.multicast.phone_streams[i - 4] for all twelve); plan's counts and laptop.quiet_streams cover them. */
    hub_api_stream_src_t stream_all[HUB_API_STREAMS_ALL];
    /* Added 2026-10-25 (ADR-0035, control-api.md "The encoder card in the plan"): status.plan's end fields (the count
     * of source encoder, the card's bitrate, the multicast rate) and status.multicast.encoder. plan.text is
     * hub_api_plan_text_card(&plan, &card, ...). */
    hub_api_plan_card_t card;
    hub_api_encoder_t encoder;
    /* Added 2026-11-03 (control-api.md "The panel"): status.multicast.encoder_ended (bit s-1: stream s is in the plan
     * and nobody sends it) and encoder_late (per stream, the card's frames dropped as later than their send time). */
    uint16_t encoder_ended;
    uint32_t encoder_late[HUB_API_STREAMS_ALL];
} hub_ctl_plan_t;

/** info.features.encoder_card: this build has the encoder card's code (net_mcast's NET_MCAST_ENCODER, hub_enc). It
 *  says nothing about the card being there: that is status.multicast.encoder.state. Any task. */
bool hub_ctl_encoder_card_supported(void);

/**
 * The plan summary, the laptop and each stream's source and health, from p4-mcast's net_mcast_get_stats()
 * and the live profile (planned, quality). bitrate_kbps, complexity and reason are the build's
 * (CONFIG_HUB_MCAST_BITRATE, _COMPLEXITY, HUB_API_PLAN_BUILD) until net_mcast reports its quality step.
 * Any task, never blocks but on the getters' lock (2026-10-26), then hub_ctl's lock for the profile.
 */
void hub_ctl_get_plan(hub_ctl_plan_t *out);

/* ==== Captions on phones (ADR-0026). Added 2026-10-07 (contract/control-api-captions; control-api.md
 * "Captions on phones"). The actions are hub_ctl_do() with HUB_API_CMD_CAPTION_UPLOAD / _DELETE / _LIVE and
 * rq->cc from hub_api_cc_parse(); the lists live in PSRAM, RAM only. ==== */

/** One caption session for status.captions.sessions[]. */
typedef struct {
    bool used;              /* a list, or a live session */
    uint8_t kind;           /* hub_api_cc_kind_t */
    char lang[4];
    char label[HUB_API_CC_LABEL_MAX + 1];
    uint32_t film;          /* 0 for live */
    uint64_t hash;          /* 0 for live */
    uint32_t bytes, cues, pieces;
    uint8_t air;            /* 0 waiting, 1 on_air (hub_api_cc_air_name()) */
    bool plays;             /* its film is the timeline's film */
} hub_ctl_cc_session_t;

/** net_mcast's caption counters (net_mcast_get_stats() cc_*; docs/multicast.md "The hub's side: captions"). Added
 *  2026-10-29 (p4-ctl/captions-wiring): for the hub's own lines and a later status field; not in the JSON yet. */
typedef struct {
    uint8_t sessions;            /* bit s-1: caption session s is announced */
    uint8_t lists;               /* ... and has a cue list (the others: live cues only) */
    uint32_t list_bytes;         /* the lists net_mcast holds */
    uint32_t pieces, timelines, live, push, send_errors;
    bool report;                 /* net_mcast took a position report: */
    bool report_approx;          /* ... placed by its arrival */
    bool report_stale;           /* ... more than 5 s ago */
    uint8_t report_state;        /* 0 stopped, 1 playing, 2 paused */
    uint32_t report_film, report_position_ms;
} hub_ctl_cc_net_t;

/** info.captions and status.captions. */
typedef struct {
    bool accepts;           /* info.captions.accepts: this build sends captions (CONFIG_HUB_MCAST_CAPTIONS, since
                               2026-10-29); false: the actions are NOT_SUPPORTED */
    bool on_air;            /* the phone streams send caption sessions (net_mcast: cc_on and running) */
    uint32_t stored_bytes;
    hub_ctl_cc_session_t session[HUB_API_CC_SESSIONS]; /* index = session - 1 */
    bool upload;            /* an unfinished upload: */
    uint8_t upload_session;
    uint32_t upload_received, upload_size;
    bool have_timeline;     /* false: status.captions.timeline null */
    hub_api_cc_timeline_t timeline;
    /* Added 2026-10-29 (p4-ctl/captions-wiring): */
    hub_ctl_cc_net_t net;   /* net_mcast's counters (zeros in a build without captions) */
    /* Added 2026-10-29 (contract/p4-ctl-captions-ad): */
    bool kind_ad;           /* info.captions.kinds has "ad": this build sends audio description lists (accepts and
                               net_proto's NP_CAPTION_HAS_AD); false: a kind-4 list is NOT_SUPPORTED */
} hub_ctl_captions_t;

/** Any task, never blocks but on the getters' lock (net_mcast's stats), then hub_ctl's lock. */
void hub_ctl_get_captions(hub_ctl_captions_t *out);

/* ==== The audio task's health (ADR-0028 point 2). Added 2026-10-08 (contract/control-api-stall; control-api.md
 * "status.audio"). ==== */

/**
 * status.audio.stall from p4-audio's stall watchdog (audio_hub_get_stats(): stall, stall_recent, blocks_per_s,
 * load_pct, behind_s, slow_blocks, late_blocks, held_us_max, lean, lean_s), the names from
 * audio_hub_stall_cause_name() / audio_hub_tap_kind_name() (static strings). The line: hub_api_stall_text().
 * Any task, never blocks but on the getters' lock (2026-10-26) (audio_hub copies its record consistently).
 * Since 2026-11-05 `followed` true and `alarm` from the control task's hub_api_stall_follow() (twice a second, with
 * audio_hub's underruns and every bus's tdm_underruns): control-api.md "When the line is an alarm".
 */
void hub_ctl_get_stall(hub_api_stall_t *out);

/* ==== The kit's load and each stream's sound (ADR-0028 points 4-7). Added 2026-10-08 (contract/control-api-load;
 * control-api.md "status.load"). ==== */

/** status.load, per stream sound / shared_with and the sender's counters. */
typedef struct {
    hub_api_load_t load;                     /* status.load (its text: hub_api_load_text()) */
    uint8_t sound[HUB_API_STREAMS_ALL];      /* net_mcast_sound_t, 0..3 the broadcasts', 4.. [phone.1..12]
                                                (hub_api_sound_name()) */
    uint8_t shared_with[HUB_API_STREAMS_ALL]; /* a shared stream: the stream number it follows; else 0 */
    uint32_t tap_overruns, late_blocks, log_lines_lost; /* status.multicast */
} hub_ctl_load_t;

/**
 * From p4-mcast's net_mcast_get_stats() (multicast.md "Status: load and sound": share_sleep, sound_all,
 * share_leader_all, load_cycle_pct, load_margin_pct, streams_with_sound / _shared / _asleep / _not_sent,
 * frames_lost, governor_short; tap_overruns, late_blocks, log_lines_lost). Any task, never blocks but on
 * the getters' lock (2026-10-26).
 */
void hub_ctl_get_load(hub_ctl_load_t *out);

/* ==== Listeners: the phones' reports (ADR-0034). Added 2026-10-19 (p4-ctl/listeners; control-api.md "Listeners").
 * The table is p4-mcast's (net_mcast_get_reports()); hub_ctl copies it into PSRAM and builds the answer with
 * hub_api_lsn_answer() / hub_api_lsn_summary(); the transports write the JSON. ==== */

/**
 * info.features.listeners: this build has the phone streams and net_mcast's REPORT table (CONFIG_HUB_MULTICAST and
 * CONFIG_HUB_MCAST_REPORTS) and the copy's PSRAM was found at hub_ctl_init(). False: GET /api/v1/listeners answers
 * NOT_SUPPORTED with HUB_API_LSN_OFF_BUILD_TEXT, status.listeners is off with zeros.
 */
bool hub_ctl_listeners_supported(void);

/**
 * GET /api/v1/listeners: stream (0 = every stream, else 1..16) and n (0..HUB_API_LSN_LIST_MAX) as hub_api_lsn_query()
 * returned them. HUB_API_OK with *out filled; HUB_API_ERR_NOT_SUPPORTED (out off, empty) when
 * !hub_ctl_listeners_supported(); HUB_API_ERR_BAD_ARG for a stream or n outside (the transport checks the query
 * first). out is about 12 KB: allocate it, never on a task's stack. A read: not journaled. Any task; the work (tens of
 * ms at worst: 500 phones on one stream) runs under a lock of its own, hub_ctl's lock only for the stream names.
 */
hub_api_err_t hub_ctl_get_listeners(int stream, unsigned n, hub_api_lsn_answer_t *out);

/** status.listeners (the totals in one pass; off with zeros in a build without listeners). Any task. */
void hub_ctl_get_listeners_summary(hub_api_lsn_summary_t *out);

/* ==== The Auracast chain (control-api.md "The Auracast chain"). Added 2026-10-24. The actions are hub_ctl_do() with
 * HUB_API_CMD_AURACAST_LATENCY (rq->us) and HUB_API_CMD_CHAN_MAP (rq->list: avoid_wifi as sent); both settings are
 * kept in /sdcard/kit.ini (sdstore's hub_storage_kit_read() / _write() once they exist: HUB_STORAGE_KIT_INI; until
 * then they hold for one boot) and applied again at start (hub_ctl_init()). The measured Auracast latency reaches
 * audio_hub_set_path_latency_us() from the control task within half a second. ==== */

/**
 * The Bluetooth data channel map for the S31 links (SET_CHAN_MAP, link-protocol.md): the venue's map from the
 * setting, all 37 channels without one. The same map for every S31. Any task, never blocks (a spinlock copy); valid
 * from hub_ctl_init() on, so before hub_link_start(). Returns a number that grows with every change of the map (1
 * after hub_ctl_init()). hub_ctl also hands every map to hub_link_set_chan_map() itself once p4-link's hub_link has
 * it (HUB_LINK_CHAN_MAP).
 */
uint32_t hub_ctl_get_chan_map(uint8_t map[HUB_API_CHAN_MAP_LEN]);

/** status.chan_map: the setting, whether kit.ini holds it, and `applied` from the S31s' last STATUS. Any task. */
void hub_ctl_get_chan_map_setting(hub_api_chan_map_t *out);

/* ==== The answer cache of the polled reads (control-api.md "How fresh the answers are"). Added 2026-10-26 after
 * the bench's control API load test (show-ready step 4 part A): about 25 answers a second slowed the audio
 * task. ==== */

/**
 * A number that grows with every change made through hub_ctl: every hub_ctl_do() (taken or refused), a hub
 * confirmation answered, and what the control task notices (the state, a push finished, a confirmation expired,
 * the player gone quiet, new findings), hub_ctl_set_profile_source(). Any task, never blocks (an atomic).
 */
uint32_t hub_ctl_generation(void);

/**
 * The answer `id` (hub_api_cache_id_t: GET status, GET info) into out (cap bytes): a copy of the last one when it is
 * younger than hub_api_cache_max_age_ms(id) and hub_ctl_generation() did not change since, else build(ctx, out, cap,
 * status) (the transport's writer, run without any hub_ctl lock) and its bytes kept when *status is 200. Returns the
 * length as build returns it, *status the answer's status. The kept answers live in PSRAM (a build without PSRAM,
 * or an unknown id: every answer is built, as before). Any task; the cache's own lock is held only for a copy (about
 * 22 KB for status), never during a build. The bytes of a copy are those of the build it copies.
 */
size_t hub_ctl_answer_cached(hub_api_cache_id_t id, hub_api_cache_build_fn build, void *ctx, char *out, size_t cap,
                             int *status);

/** The counters of the answer `id` (copies, builds, builds not kept); zeros for an unknown id. Any task. */
void hub_ctl_answer_cache_stats(hub_api_cache_id_t id, uint32_t *hits, uint32_t *builds, uint32_t *not_kept);

/* ==== The hub's address and restart (control-api.md "The hub's address and restart"). Added 2026-10-26. The actions
 * are hub_ctl_do() with HUB_API_CMD_HUB_ADDRESS (rq->address .. rq->clear as sent; the five lines of control.ini
 * through sdstore's hub_storage_set_hub_address(), counted from the next start) and HUB_API_CMD_RESTART (the hub
 * restarts HUB_API_RESTART_DELAY_MS after the answer). Both refused in show mode and while a film plays
 * (FILM_PLAYING, hub_api_film_check()); restart asks for confirm on air. info.venue's five hub_* keys are
 * hub_ctl_get_venue()'s hub_storage_venue_t fields (hub_ip .. hub_addr_key). ==== */

/**
 * info.features.hub_address: this build has the network (CONFIG_HUB_MULTICAST: the Ethernet) and sdstore's write of
 * the address (HUB_STORAGE_VENUE_HUB_ADDRESS). False: hub_address answers NOT_SUPPORTED. (info.features.restart is
 * true on every hub with this addition.) Any task.
 */
bool hub_ctl_network_supported(void);

/**
 * status.network: this boot's way (the setting read at mount, else the build's: mode, dhcp_wait), the interface's
 * address now with where it came from and since when (hub_ctl's control task reads esp_netif twice a second: within
 * half a second; p4-mcast's getter of the address state replaces it once it lands), and the next start's way after a
 * hub_address this boot (has_next). The line: hub_api_net_text(). Any task, never blocks but on hub_ctl's lock (a
 * copy).
 */
void hub_ctl_get_network(hub_api_net_t *out);

/* ==== Stereo, the hub's id and the line out (control-api.md "Stereo, the hub's id and the line out", ADR-0036). Added
 * 2026-10-28. Read only. The versions' stereo / usb_channel_r come from the live profile (hub_ctl_get_profile()) with
 * hub_api_version_right(). ==== */

/** info.hub_id: "inclusia-" and the hub P4's Ethernet MAC (esp_read_mac ESP_MAC_ETH, from the eFuse). Any task. */
void hub_ctl_get_hub_id(char out[HUB_API_HUB_ID_MAX]);

/** info.stereo, status.multicast.*.channels, status.broadcasts[].air_stereo. From net_mcast's stats since 2026-11-02
 *  (ADR-0036 S2): the encoder card's limit and each stream's channels; Auracast mono until S3. Any task. */
void hub_ctl_get_stereo(hub_api_stereo_t *out);

/** info.line_out and status.line_out (either may be NULL): audio_hub's line out (variant dac5122, 2026-11-03) with the
 *  live profile's names and routes; without the DAC hub_api_line_out_none(): absent. Any task. Since 2026-11-04 the
 *  hall's own pair: hub_ctl hands the live profile's [line_out] to audio_hub_set_line_out() at hub_ctl_init() and with
 *  every profile it takes (reload_profile, profile_apply), and a source `usb` reads here with its USB channels. */
void hub_ctl_get_line_out(hub_api_line_out_info_t *info, hub_api_line_out_t *now);

/* ==== Each version's role and the film's original language (control-api.md "Each version's role and the film's
 * original language"). Added 2026-10-29 (contract/p4-ctl-captions-ad). Read only. ==== */

/** The versions' `role` (by hub stream, as hub_api_stereo_t.channels) and status.profile.original_lang, from the live
 *  profile since 2026-11-02 (a profile that does not say: "unknown", ""). Any task. */
void hub_ctl_get_roles(hub_api_roles_t *out);

/* ==== The panel (control-api.md "The panel: its answer, the change counter and its reads", ADR-0041). Added 2026-11-03
 * (contract/p4-ctl-panel). The answer to a hub confirmation is hub_ctl_do() with HUB_API_CMD_PENDING_ANSWER, who = touch:
 * hub_panel's who is {HUB_API_FROM_TOUCH, "panel", NULL}; no other transport may use that origin. ==== */

/**
 * status.change_count (PANEL_LEVELS' `change`): moves when something a screen shows changes that does not tick by itself:
 * compare with "different". At least 1, never blocks (an atomic), any task. Moves after hub_ctl_generation(), so a status
 * read because it moved is built anew; a transport reads it BEFORE the rest of its snapshot, so that a change during the
 * build means one read too many, never one too few.
 */
uint32_t hub_ctl_change_count(void);

/** p4-link's hub_panel, for each valid frame from the panel: status.panel. Any task, never blocks (an atomic). */
void hub_ctl_panel_heard(void);

/** status.panel. Any task, never blocks. */
void hub_ctl_get_panel(hub_api_panel_t *out);

/** status.network.querier from hub_net_querier_get() (off in a build without the querier). Any task, never blocks. */
void hub_ctl_get_querier(hub_api_querier_t *out);

#ifdef __cplusplus
}
#endif
