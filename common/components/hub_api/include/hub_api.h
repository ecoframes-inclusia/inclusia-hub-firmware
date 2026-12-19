/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_api - the pure logic of the hub's control API (docs/control-api.md): the SETUP / ON AIR / SHOW
 * states, the guard table, the error codes, route checks and texts, what a profile change
 * interrupts (show-profile.md "Applies"), the USB card check, the routing-check findings with
 * their dismissals and texts, the actions as requests with who asks and their journal entries, and
 * the PIN check with its lockout.
 *
 * hub_ctl (fw-p4-hub) applies these rules to the live hub; the transports (p4-web, hubctl) will use
 * the names and HTTP statuses. Pure C: no allocation, no locks, no ESP-IDF; host-tested
 * (tests/host, test/test_hub_api.c).
 *
 * Contract "hub-control-api". Numbering as in C elsewhere:
 * broadcasts 0..SHOW_MAX_BROADCASTS-1 in profile order, USB channels 0-based.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "router.h"
#include "router_check.h"
#include "show_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- */
/* States and errors                                                          */
/* ------------------------------------------------------------------------- */

typedef enum {
    HUB_API_SETUP = 0, /* show mode off, not on air */
    HUB_API_ON_AIR,    /* show mode off; START asked, or an S31 slot starting / on air */
    HUB_API_SHOW,      /* show mode on, on air or not */
} hub_api_state_t;

/** The state from its three inputs (control-api.md "States"). */
hub_api_state_t hub_api_state(bool show_mode, bool on_air_asked, bool slot_on_air);

/** "setup", "on_air", "show" (status.state). */
const char *hub_api_state_name(hub_api_state_t s);

/** The error codes of control-api.md ("Errors"); HUB_API_OK = success. */
typedef enum {
    HUB_API_OK = 0,
    HUB_API_ERR_BAD_REQUEST,
    HUB_API_ERR_BAD_ARG,
    HUB_API_ERR_PIN_REQUIRED,
    HUB_API_ERR_PIN_WRONG,
    HUB_API_ERR_PIN_NOT_SET,
    HUB_API_ERR_NOT_FOUND,
    HUB_API_ERR_SHOW_MODE,
    HUB_API_ERR_CONFIRM_REQUIRED,
    HUB_API_ERR_NO_SUGGESTION,
    HUB_API_ERR_INVALID,
    HUB_API_ERR_LOCKED_OUT,
    HUB_API_ERR_NOT_SUPPORTED,
    HUB_API_ERR_BUSY,
    HUB_API_ERR_NO_CARD,
    HUB_API_ERR_FILM_PLAYING, /* 409: a caption list of the film that plays would change (ADR-0026; added 2026-10-07) */
} hub_api_err_t;

/** The `error` code ("OK" for HUB_API_OK, "?" if out of range). */
const char *hub_api_err_name(hub_api_err_t e);

/** Its HTTP status (200 for HUB_API_OK). */
int hub_api_err_http(hub_api_err_t e);

/* ------------------------------------------------------------------------- */
/* Guards (control-api.md "Guards")                                           */
/* ------------------------------------------------------------------------- */

/** A row of the guard table. */
typedef enum {
    HUB_API_ACT_START = 0,
    HUB_API_ACT_STOP,
    HUB_API_ACT_SHOW_ON,
    HUB_API_ACT_SHOW_OFF,
    HUB_API_ACT_ROUTING_TEST_ON,
    HUB_API_ACT_ROUTING_TEST_OFF,
    HUB_API_ACT_MONITOR_ON,   /* local listening to a channel or a broadcast */
    HUB_API_ACT_MONITOR_OFF,
    HUB_API_ACT_ROUTE,        /* route, route_reset, suggestion_apply */
    HUB_API_ACT_DISMISS,      /* suggestion_dismiss */
    HUB_API_ACT_PROFILE_LOAD, /* reload_profile, profile_apply */
    HUB_API_ACT_PROFILE_FILE, /* profile_save, profile_delete */
    /* Added 2026-09-27 (local listening, p4-monout). */
    HUB_API_ACT_MONITOR_VOLUME, /* the P4 speaker's volume: allowed in every state, like brightness */
    /* Added 2026-10-02 (ADR-0017). */
    HUB_API_ACT_NOW_PLAYING, /* the Show Player's report: allowed in every state (it changes nothing heard) */
    /* Added 2026-10-24 (the Auracast chain). */
    HUB_API_ACT_AURACAST_LATENCY, /* as a route: confirm if heard on air, refused in show mode */
    HUB_API_ACT_CHAN_MAP,         /* allowed on air (the transmitters take it at their next start), refused in show mode */
    /* Added 2026-10-26 (the hub's address and restart). Both are also refused while a film plays (hub_api_film_check(),
     * the caller's): the guard table has no film. */
    HUB_API_ACT_HUB_ADDRESS, /* allowed on air (it counts from the next start), refused in show mode */
    HUB_API_ACT_RESTART,     /* confirm on air (every broadcast stops), refused in show mode */
} hub_api_action_t;

/** Who asks: the touchscreen confirms with its own dialogs and 2 s holds; the others are remote. */
typedef enum {
    HUB_API_FROM_TOUCH = 0,
    HUB_API_FROM_CABLE,
    HUB_API_FROM_LAN,
} hub_api_origin_t;

/**
 * The guard table.
 * @param changes    the action changes something that is heard (false: e.g. the same route again,
 *                   STOP while stopped, a profile that differs only in `live` keys); such an action
 *                   needs no confirmation on air, but show mode still refuses what it refuses
 * @param confirmed  the operator confirmed (the `confirm` field; the touchscreen after its dialog)
 * @param hub_confirm set to true when the action is allowed but a remote request must first be
 *                   confirmed on the touchscreen (leaving show mode); may be NULL
 * @return HUB_API_OK, HUB_API_ERR_SHOW_MODE or HUB_API_ERR_CONFIRM_REQUIRED
 */
hub_api_err_t hub_api_guard(hub_api_state_t st, hub_api_action_t act, bool changes, bool confirmed,
                            hub_api_origin_t from, bool *hub_confirm);

/* ------------------------------------------------------------------------- */
/* Routes (control-api.md "Routing")                                          */
/* ------------------------------------------------------------------------- */

/** What one broadcast plays: USB channel ch (-1 = silence), mixed to mono with ch2 (-1 = no mix). */
typedef struct {
    int8_t ch;
    int8_t ch2;
} hub_api_route_t;

#define HUB_API_ROUTE_SILENCE ((hub_api_route_t){ROUTER_SILENCE, -1})

/**
 * Check a requested route against this USB build: ch and ch2 must be -1 or below in_channels,
 * ch2 different from ch; a silent route (ch < 0) drops ch2. Writes the normalised route to *out.
 * @return HUB_API_OK or HUB_API_ERR_BAD_ARG
 */
hub_api_err_t hub_api_route_check(int ch, int ch2, uint8_t in_channels, hub_api_route_t *out);

/** Two routes that sound the same: both silent, the same channel, or the same pair in any order. */
bool hub_api_route_same(hub_api_route_t a, hub_api_route_t b);

/** Router output of broadcast `index` (bus * ROUTER_SIDES + side), or -1 if disabled or not placed. */
int hub_api_output_of(const show_profile_t *p, int index);

/**
 * The enabled broadcast on router output `output` (bus * ROUTER_SIDES + side, which is also the
 * broadcast-feed channel of audio_hub and monitor_out), or -1: the reverse of hub_api_output_of().
 * Added 2026-09-27.
 */
int hub_api_broadcast_of_output(const show_profile_t *p, int output);

/**
 * The profile's routes, read from router_map_from_profile() (so they carry mixes exactly as the
 * router plays them); a disabled or misplaced broadcast gets HUB_API_ROUTE_SILENCE.
 */
void hub_api_profile_routes(const show_profile_t *p, uint8_t in_channels,
                            hub_api_route_t routes[SHOW_MAX_BROADCASTS]);

/**
 * The map that plays: router_map_from_profile(p) with each enabled broadcast's output fed by
 * routes[index] instead (no overrides: the routing test adds its own). Always a valid map for
 * in_channels when every route passed hub_api_route_check().
 * @return false if router_map_from_profile() had to leave a broadcast out (the map is filled anyway)
 */
bool hub_api_build_map(const show_profile_t *p, uint8_t in_channels,
                       const hub_api_route_t routes[SHOW_MAX_BROADCASTS], router_map_t *out);

/*
 * Buses of 4 slots (s31tdm, our Option A: one S31 per bus with 4 languages; added 2026-10-24). bus_slots is
 * the hub's slots a bus (audio_hub_bus_slots(): 2 = stereo I2S, 4 = TDM). With 4, and a router that has the bus
 * slots 2-3 (router.h ROUTER_TDM_SLOTS, p4-audio/s31tdm), a broadcast on slot 2 or 3 of board A/B plays on bus 0/1
 * slot 2/3 (router_map_from_profile_slots(), map.hi_*); any other case is exactly the function without _slots.
 * Live routes, the routing check and local listening keep to slots 0 and 1 (hub_api_output_of()); slots 2 and 3
 * play the profile's route (or the one given in routes[]).
 */
/** Bus and slot of broadcast `index` for bus_slots slots a bus (false: disabled, or a slot this hub does not send). */
bool hub_api_slot_of(const show_profile_t *p, int index, uint8_t bus_slots, int *bus, int *slot);

/** hub_api_profile_routes() for bus_slots slots a bus: slots 2-3 from the map's hi_* fields. */
void hub_api_profile_routes_slots(const show_profile_t *p, uint8_t in_channels, uint8_t bus_slots,
                                  hub_api_route_t routes[SHOW_MAX_BROADCASTS]);

/** hub_api_build_map() for bus_slots slots a bus: routes[] also feed slots 2-3 (map.hi_*). */
bool hub_api_build_map_slots(const show_profile_t *p, uint8_t in_channels, uint8_t bus_slots,
                             const hub_api_route_t routes[SHOW_MAX_BROADCASTS], router_map_t *out);

/** "USB 3", "USB 3+4 (mono mix)" (1-based, lower channel first) or "silence". Returns buf. */
const char *hub_api_route_text(hub_api_route_t r, char *buf, size_t len);

/** The on-air confirmation: "<name> will carry USB 3+4 (mono mix)." / "<name> will be silent." */
const char *hub_api_route_confirm_text(const char *name, hub_api_route_t r, char *buf, size_t len);

/* ------------------------------------------------------------------------- */
/* Profiles (control-api.md "Profiles")                                       */
/* ------------------------------------------------------------------------- */

/* What a profile change interrupts: the Applies column of show-profile.md, as bits. */
#define HUB_API_IMPACT_LIVE  (1u << 0) /* shown only (names of the show, mode) */
#define HUB_API_IMPACT_AUDIO (1u << 1) /* the P4's audio path: routes, extra_delay_ms */
#define HUB_API_IMPACT_BCAST (1u << 2) /* restarts the broadcasts in *restarts */
#define HUB_API_IMPACT_ALL   (1u << 3) /* restarts every enabled broadcast (tx_power_dbm) */
#define HUB_API_IMPACT_MCAST (1u << 4) /* the phone streams (applied at the next start today) */
#define HUB_API_IMPACT_SYNC  (1u << 5) /* the presentation time T (presentation_ms, ADR-0015; added 2026-10-01) */
#define HUB_API_IMPACT_PHONE (1u << 6) /* phone-only streams re-announced, started or stopped (ADR-0019; added 2026-10-05) */
#define HUB_API_IMPACT_ENCODE (1u << 7) /* which phone streams the hub encodes and their Opus bitrate: [multicast]
                                           hub_encode_max, quality (ADR-0025, show-profile.md Applies `encode`;
                                           added 2026-10-06, compared once show_profile has the keys) */
#define HUB_API_IMPACT_HEARD                                                                                  \
    (HUB_API_IMPACT_AUDIO | HUB_API_IMPACT_BCAST | HUB_API_IMPACT_ALL | HUB_API_IMPACT_MCAST | HUB_API_IMPACT_SYNC | \
     HUB_API_IMPACT_PHONE | HUB_API_IMPACT_ENCODE)

/**
 * Compare the live profile `old` with `neu` key by key (show-profile.md, "Applies"). Routes
 * (usb_channel, mix_with) are compared as the router plays them (hub_api_profile_routes), so a
 * change that the router does not hear is not a change. Keys of broadcasts disabled in both are
 * ignored; input_channels is the card check's (hub_api_card_check).
 * Phone-only streams (2026-10-05, ADR-0019): enabled/name/lang/program_info are PHONE
 * (hub_api_profile_phone_changes()), a route change while enabled in both is AUDIO, a group change
 * (group.pN, the default for an all-zero one) is MCAST; streams disabled in both are ignored.
 * @param restarts bit i set when broadcast i restarts (BCAST, or ALL for every enabled one); may be NULL
 * @return HUB_API_IMPACT_* bits, 0 if nothing changes
 */
unsigned hub_api_profile_impact(const show_profile_t *old, const show_profile_t *neu, uint8_t in_channels,
                                unsigned *restarts);

/** "live", "audio", "bcast", "all", "mcast", "sync", "phone", "encode" joined by commas in bit order, e.g.
 *  "audio,bcast". Returns buf. */
const char *hub_api_impact_names(unsigned impact, char *buf, size_t len);

/**
 * The on-air confirmation of a profile change, the first that applies: "Applying restarts Cinema INT
 * and Cinema EL: their listeners lose sound for a few seconds." / HUB_API_SYNC_CONFIRM_TEXT (sync) /
 * "Applying changes what the broadcasts carry." / "Applying changes the phone streams (from the next
 * start)." / HUB_API_PHONE_CONFIRM_TEXT (phone, 2026-10-05; hub_api_phone_confirm_text() names the
 * streams) / HUB_API_ENCODE_CONFIRM_TEXT (encode, 2026-10-06) / "" when nothing is heard.
 */
const char *hub_api_impact_confirm_text(const show_profile_t *neu, unsigned impact, unsigned restarts,
                                        char *buf, size_t len);

/* The on-air question of a change of [multicast] hub_encode_max or quality (HUB_API_IMPACT_ENCODE). */
#define HUB_API_ENCODE_CONFIRM_TEXT                                                                          \
    "Applying changes which phone streams the hub encodes and their quality: a phone stream may lose sound " \
    "for a moment."

/* ---- Phone-only streams (control-api.md "Phone-only streams", ADR-0019). Added 2026-10-05. ---- */

/* The on-air question of a phone-only change without the streams' names. */
#define HUB_API_PHONE_CONFIRM_TEXT                                                                             \
    "Applying updates the phone-only streams: no Auracast broadcast restarts; phones playing a stream that is " \
    "switched off lose it."

/**
 * The phone-only streams whose Applies-`phone` keys (enabled, name, lang, program_info) differ between
 * the live profile `old` and `neu`: bit i = phone[i] (phone_changes 1..12 in the answers; 1..4 before
 * 2026-10-07). A stream disabled in both is ignored. Non-zero exactly when hub_api_profile_impact() has
 * HUB_API_IMPACT_PHONE.
 */
unsigned hub_api_profile_phone_changes(const show_profile_t *old, const show_profile_t *neu);

/**
 * The on-air question of a profile change whose first heard impact is `phone`: "Applying updates Cinema
 * CLEAR and Cinema FR on the phones: no Auracast broadcast restarts; phones playing a stream that is
 * switched off lose it." Names from neu ("phone stream N" for one without a name); phones = 0 gives
 * HUB_API_PHONE_CONFIRM_TEXT. Returns buf.
 */
const char *hub_api_phone_confirm_text(const show_profile_t *neu, unsigned phones, char *buf, size_t len);

/** True when any phone-only stream is in use (show_profile_phone_in_use(), streams 1..12 since 2026-10-07):
 *  the status then carries the phone-stream fields; else none of them (control-api.md "When the fields are
 *  there"). */
bool hub_api_phone_streams_in_use(const show_profile_t *p);

/** Phone stream i's multicast group (group.p<i+1>), the default 239.255.10.(5+i):(5012+2i) for an
 *  all-zero one. i outside 0..SHOW_MAX_PHONE_STREAMS_ALL-1 (11 since 2026-10-07; 3 before): all zero. */
show_mcast_group_t hub_api_phone_group(const show_profile_t *p, int i);

/** status.phone_streams[].air */
typedef enum {
    HUB_API_PHONE_OFF = 0, /* not enabled in the live profile */
    HUB_API_PHONE_WAITING, /* enabled, not sent now (phone streams not running, waits for the next start,
                              or a firmware that does not send phone-only streams yet) */
    HUB_API_PHONE_ON_AIR,  /* encoded and announced */
} hub_api_phone_air_t;

/** "off", "waiting", "on_air" ("?" outside). */
const char *hub_api_phone_air_name(hub_api_phone_air_t a);

/** What the hub knows of one phone-only stream now (hub_ctl_get_phone_streams()); its profile keys come
 *  from the live profile. Fields may be added at the end. */
typedef struct {
    hub_api_phone_air_t air;
    uint32_t copies;  /* phones with a direct copy now (status.direct.per_phone_stream, .copies) */
    uint32_t packets; /* RTP packets sent (status.multicast.phone_streams[].packets) */
    uint32_t errors;  /* packets the network stack did not take (.errors) */
} hub_api_phone_live_t;


/**
 * The USB card check (decision of 2026-09-26): p->input_channels says which card the profile was
 * written for and must equal this hub's card_channels (usb_audio_channels()).
 * Since 2026-09-27 the same function as show_profile_check_card() (show_profile owns the rule; new
 * code calls that one); kept for existing callers.
 * @return false with "profile for the 4-channel USB card; this Inclusia has the 8-channel card" in err
 *         ("this hub has" before the naming of 2026-10-04; show_profile writes the text)
 */
bool hub_api_card_check(const show_profile_t *p, uint8_t card_channels, char *err, size_t len);

/* ------------------------------------------------------------------------- */
/* Routing-check findings (control-api.md "Routing check")                    */
/* ------------------------------------------------------------------------- */

/* The kinds, with the values of router_check_kind_t (router_check.h). */
typedef enum {
    HUB_API_FINDING_NONE = 0,
    HUB_API_FINDING_SILENT = 1,
    HUB_API_FINDING_DUPLICATE,
    HUB_API_FINDING_PAIR_UNMIXED,
    HUB_API_FINDING_PAIR_SPLIT,
    HUB_API_FINDING_MIX_HALF_SILENT,
    HUB_API_FINDING_MIX_ANTIPHASE,
    HUB_API_FINDING_MIX_NOT_PAIR,
} hub_api_finding_kind_t;

#define HUB_API_FINDING_KINDS 8 /* NONE .. MIX_NOT_PAIR */

/** One broadcast's finding (router_check_finding_t, with outputs turned into broadcasts). */
typedef struct {
    uint8_t kind;           /* hub_api_finding_kind_t; NONE = no finding */
    int8_t ch, ch2;         /* what it plays: channel, second channel of a mix or -1 */
    int8_t other;           /* the other broadcast (DUPLICATE, PAIR_SPLIT), or -1 */
    int8_t sug_ch, sug_ch2; /* the suggested route; sug_ch -1 = none (the operator chooses) */
    bool dismissed;         /* the operator dismissed it and nothing changed since */
} hub_api_finding_t;

/** "SILENT", "DUPLICATE", ... ("" for NONE, "?" if out of range). */
const char *hub_api_finding_kind_name(unsigned kind);

/**
 * One finding per broadcast from router_check_run()'s findings (one per output): each output and
 * `other` output becomes the enabled broadcast placed there (hub_api_broadcast_of_output()); a
 * finding on an output without a broadcast is dropped. Broadcasts without a finding get
 * HUB_API_FINDING_NONE; `dismissed` is false (hub_api_apply_dismissals() sets it). Added 2026-09-27.
 */
void hub_api_findings_from_check(const show_profile_t *p, const router_check_finding_t *f, size_t n,
                                 hub_api_finding_t out[SHOW_MAX_BROADCASTS]);

/** Dismissals: per broadcast, the finding and the route it was dismissed for. Zero = none. */
typedef struct {
    bool on[SHOW_MAX_BROADCASTS];
    hub_api_finding_t f[SHOW_MAX_BROADCASTS];
    hub_api_route_t route[SHOW_MAX_BROADCASTS];
} hub_api_dismissals_t;

/** Dismiss broadcast index's finding f, which it has while playing `route`. */
void hub_api_dismiss(hub_api_dismissals_t *d, int index, const hub_api_finding_t *f, hub_api_route_t route);

/**
 * Mark the findings the operator dismissed (findings[i].dismissed) and forget every dismissal whose
 * finding or route changed since (the finding then shows again). Call with every new set of findings.
 */
void hub_api_apply_dismissals(hub_api_dismissals_t *d, hub_api_finding_t findings[SHOW_MAX_BROADCASTS],
                              const hub_api_route_t routes[SHOW_MAX_BROADCASTS]);

/**
 * The finding as one sentence (control-api.md), with the broadcasts' names from p, e.g. "Cinema INT
 * plays USB 1, one half of the stereo pair USB 1+2. Suggested: USB 1+2 (mono mix)." Returns buf.
 */
const char *hub_api_finding_text(const hub_api_finding_t *f, int index, const show_profile_t *p, char *buf,
                                 size_t len);

/* ------------------------------------------------------------------------- */
/* Requests, who asks, the journal (control-api.md "Actions", "Journal")       */
/* Added 2026-09-27 (contract/hub-control-api-remote).                         */
/* ------------------------------------------------------------------------- */

/** The actions of POST /api/v1/action/<name>, in the order of control-api.md's table. */
typedef enum {
    HUB_API_CMD_START = 0,
    HUB_API_CMD_STOP,
    HUB_API_CMD_SHOW_MODE,
    HUB_API_CMD_ROUTING_TEST,
    HUB_API_CMD_MONITOR,
    HUB_API_CMD_MONITOR_VOLUME,
    HUB_API_CMD_ROUTE,
    HUB_API_CMD_ROUTE_RESET,
    HUB_API_CMD_SUGGESTION_APPLY,
    HUB_API_CMD_SUGGESTION_DISMISS,
    HUB_API_CMD_RELOAD_PROFILE,
    HUB_API_CMD_PROFILE_APPLY,
    HUB_API_CMD_PROFILE_SAVE,
    HUB_API_CMD_PROFILE_DELETE,
    HUB_API_CMD_NOW_PLAYING, /* the Show Player's report (ADR-0017; added 2026-10-02) */
    HUB_API_CMD_CAPTION_UPLOAD, /* captions on phones (ADR-0026; added 2026-10-07): one chunk of a cue list */
    HUB_API_CMD_CAPTION_DELETE,
    HUB_API_CMD_CAPTION_LIVE,
    HUB_API_CMD_AURACAST_LATENCY, /* the Auracast chain (added 2026-10-24): the measured Auracast path latency */
    HUB_API_CMD_CHAN_MAP,         /* the Wi-Fi channels to avoid: the Bluetooth channel map of every S31 */
    HUB_API_CMD_HUB_ADDRESS,      /* the hub's address (added 2026-10-26): control.ini's five lines, from the next start */
    HUB_API_CMD_RESTART,          /* restart the hub about 1 s after the answer (added 2026-10-26) */
    HUB_API_CMD_PENDING_ANSWER,   /* the touchscreen's answer to a hub confirmation (added 2026-11-03, ADR-0041) */
} hub_api_cmd_t;

#define HUB_API_CMDS 23 /* START .. PENDING_ANSWER (22 before 2026-11-03, 20 before 2026-10-26, 18 before 2026-10-24, 15
                           before 2026-10-07, 14 before 2026-10-02) */

/** The action's <name>: "start", "stop", ... ("?" if out of range). */
const char *hub_api_cmd_name(hub_api_cmd_t c);

/** The action named `name` (exact, lowercase). false for an unknown name. */
bool hub_api_cmd_parse(const char *name, hub_api_cmd_t *out);

/**
 * One action with its fields as numbers (C numbering: broadcasts 0..3, channels 0-based). Only the
 * fields of rq->cmd are read:
 *   stop, reload_profile                  confirmed
 *   show_mode, routing_test               on, confirmed
 *   monitor                               by_broadcast ? broadcast (-1 = off) : ch (-1 = off)
 *   monitor_volume                        volume
 *   route                                 broadcast, ch, ch2 (-1 = no mix), confirmed
 *   route_reset                           broadcast (-1 = all), confirmed
 *   suggestion_apply                      broadcast, confirmed
 *   suggestion_dismiss                    broadcast
 *   profile_apply                         name, confirmed
 *   profile_save                          name, text, text_len
 *   profile_delete                        name
 *   now_playing                           np (hub_api_np_parse(); NULL = the transport did not parse it)
 *   caption_upload, _delete, _live        cc (hub_api_cc_parse(); NULL = the transport did not parse it)
 *   auracast_latency                      us, confirmed
 *   chan_map                              list (the avoid_wifi field as sent; NULL counts as "")
 *   hub_address                           address, netmask, gateway, dhcp, dhcp_wait, clear (as sent; NULL = absent)
 *   restart                               confirmed
 */
typedef struct {
    hub_api_cmd_t cmd;
    bool confirmed;    /* the `confirm` field: the operator confirmed in the front end */
    bool on;
    int broadcast;
    int ch;
    int ch2;
    bool by_broadcast;
    int volume;
    const char *name;  /* a profile file name; NULL counts as "" */
    const char *text;  /* profile_save: the INI text (never journaled: its size is) */
    size_t text_len;
    /* Added 2026-10-02 (now_playing, ADR-0017): the report, parsed and checked by hub_api_np_parse(). */
    const struct hub_api_np_report *np;
    /* Added 2026-10-07 (captions, ADR-0026): the caption action's fields, parsed by hub_api_cc_parse(). */
    const struct hub_api_cc_req *cc;
    /* Added 2026-10-24 (the Auracast chain). The transport checks that `us` is a whole number 0..4294967295 (else
     * BAD_ARG, field us) and passes avoid_wifi as text; hub_ctl applies hub_api_latency_ok() / hub_api_chan_map_set(). */
    uint32_t us;      /* auracast_latency */
    const char *list; /* chan_map: avoid_wifi */
    /* Added 2026-10-26 (the hub's address): hub_address's fields as sent, NULL when absent; hub_ctl checks them with
     * hub_api_hub_addr_parse() (the transport checks nothing). */
    const char *address;
    const char *netmask;
    const char *gateway;
    const char *dhcp;      /* "off" or "first" */
    const char *dhcp_wait; /* seconds, with dhcp=first */
    const char *clear;     /* "1": remove the setting */
    /* Added 2026-11-03 (ADR-0041): pending_answer's `id`; the answer itself is `confirmed` (confirm=1 / confirm=0). The
     * transport checks that both fields are there and well-formed (BAD_ARG); 0 here is BAD_ARG from hub_ctl too. */
    uint32_t pending_id;
} hub_api_req_t;

/** Who asks. The touchscreen: {HUB_API_FROM_TOUCH, NULL, NULL}. */
typedef struct {
    hub_api_origin_t from;
    const char *client; /* X-Hub-Client ("op-app/0.2"), "hubctl" on the cable; NULL or "" = not named */
    const char *addr;   /* the LAN client's address ("192.168.50.20"); NULL elsewhere */
} hub_api_who_t;

/** "touch", "cable", "lan" (the journal's front end). */
const char *hub_api_origin_name(hub_api_origin_t o);

/**
 * Who asks, as the journal and the hub confirmation dialog name it: "touch", "cable hubctl",
 * "lan 192.168.50.20 op-app/0.2". Client and address are cut to 40 bytes each; spaces and control
 * characters in them become '_'. Returns buf.
 */
const char *hub_api_who_text(const hub_api_who_t *who, char *buf, size_t len);

/**
 * The journal entry of one action request (control-api.md "Journal"): who asks, the action, its fields
 * as they are sent (broadcasts 1..4, `broadcast=all`, `confirm=1` only when confirmed and the action
 * takes it, a profile's text as `bytes=N`, a file name cut to 40 bytes with spaces and control
 * characters as '_'), then " -> " and `result` (hub_api_err_name(), or "PENDING"), e.g.
 * "cable hubctl route broadcast=2 ch=2 ch2=3 confirm=1 -> OK",
 * "lan 192.168.50.20 op-app/0.2 profile_save name=a.ini bytes=812 -> OK", "touch stop confirm=1 -> OK".
 * Returns buf (160 bytes hold every entry with names of 40 bytes).
 */
const char *hub_api_journal_text(const hub_api_who_t *who, const hub_api_req_t *rq, const char *result, char *buf,
                                 size_t len);

/**
 * The operator's sentence for an error when nothing more specific is known, as api_sim writes it:
 * e.g. SHOW_MODE "Show mode is on: leave show mode first.", CONFIRM_REQUIRED "On air: confirm first.",
 * PIN_WRONG "Wrong PIN."; "" for HUB_API_OK.
 */
const char *hub_api_err_text(hub_api_err_t e);

/**
 * "<name A>, <name B> and <name C>: back to the profile's routes." for the broadcasts in `mask`
 * (bit i = broadcast i), the on-air confirmation of route_reset ("-: back to ..." for an empty mask).
 */
const char *hub_api_reset_confirm_text(const show_profile_t *p, unsigned mask, char *buf, size_t len);

/* The fixed confirmation texts of STOP and the routing test (control-api.md, api_sim). */
#define HUB_API_STOP_CONFIRM_TEXT         "Stop all broadcasts? Everyone listening loses the sound until START."
#define HUB_API_ROUTING_TEST_CONFIRM_TEXT "Routing test: every broadcast plays its identification beeps instead of the film."

/* ------------------------------------------------------------------------- */
/* The PIN (control-api.md "Authentication"). Added 2026-09-27.                */
/* ------------------------------------------------------------------------- */

#define HUB_API_PIN_MIN      6
#define HUB_API_PIN_MAX      12
#define HUB_API_PIN_TRIES    5        /* wrong PINs in a row (from any client) before the lockout */
#define HUB_API_PIN_LOCK_MS  60000u   /* the first lockout */
#define HUB_API_PIN_LOCK_MAX 900000u  /* each further wrong PIN doubles it, up to 15 min */

/** 6 to 12 digits 0-9 and nothing else. */
bool hub_api_pin_valid(const char *pin);

/**
 * a == b, taking the same time whatever the digits (up to 32 bytes of `b`; a longer b is unequal).
 * NULL counts as "".
 */
bool hub_api_pin_equal(const char *a, const char *b);

/** The lockout's state; zero = no wrong PIN yet. The caller keeps one for the hub and locks around it. */
typedef struct {
    uint32_t fails;        /* wrong PINs in a row */
    uint32_t lock_ms;      /* the last lockout's length; 0 until a lockout, and after a right PIN */
    uint64_t locked_until; /* now_ms before this: every PIN check is refused */
} hub_api_pin_guard_t;

/** What a PIN check found (for the answer's extra fields and the journal). */
typedef struct {
    uint32_t retry_after_ms; /* LOCKED_OUT: ms until PIN checks are taken again */
    int attempts_left;       /* PIN_WRONG: wrong PINs left before the lockout */
    bool counted;            /* a wrong PIN was counted (journal it) */
    bool locked_now;         /* this wrong PIN started a lockout of lock_ms (journal it) */
} hub_api_pin_result_t;

/**
 * Check the PIN of one request (api_sim's check_pin()). In this order:
 *  - `expected` NULL or "" (the hub has no PIN): PIN_NOT_SET;
 *  - locked out: LOCKED_OUT (even the right PIN), retry_after_ms;
 *  - `given` NULL or "": PIN_REQUIRED (not counted);
 *  - right: OK, and the count and the lockout length start again;
 *  - wrong: counted; the HUB_API_PIN_TRIES-th wrong one in a row, and every wrong one after it,
 *    locks PIN checks for HUB_API_PIN_LOCK_MS, doubling each time up to HUB_API_PIN_LOCK_MAX:
 *    LOCKED_OUT with retry_after_ms = the new lockout; before that PIN_WRONG with attempts_left.
 * @param now_ms a millisecond clock (the hub's time since boot)
 * @param r      may be NULL
 */
hub_api_err_t hub_api_pin_check(hub_api_pin_guard_t *g, const char *expected, const char *given, uint64_t now_ms,
                                hub_api_pin_result_t *r);

/**
 * The LAN's PIN check with ADR-0013's setting (control-api.md "Open to the LAN"; added 2026-09-29).
 * `lan_open` (the control open to the LAN without a PIN): HUB_API_OK whatever `expected` and `given`
 * hold, with no side effect (g unchanged, *r zeroed: nothing counted, nothing to journal). Otherwise
 * hub_api_pin_check() unchanged.
 * @param r may be NULL
 */
hub_api_err_t hub_api_lan_pin_check(bool lan_open, hub_api_pin_guard_t *g, const char *expected, const char *given,
                                    uint64_t now_ms, hub_api_pin_result_t *r);

/* ------------------------------------------------------------------------- */
/* The venue details (control-api.md "Venue details", ADR-0012). Added 2026-09-29. */
/* ------------------------------------------------------------------------- */

/*
 * info.venue carries sdstore's hub_storage_venue_t (hub_ctl_get_venue()). hub_api does not depend on
 * hub_storage, so these take its field and source numbers as ints: field = hub_storage_venue_field_t
 * (0 wifi_name, 1 name, 2 url), src = hub_storage_venue_src_t (0 DEFAULT, 1 SET, 2 INVALID); hub_ctl.c
 * checks at build time that the numbers match.
 */
#define HUB_API_VENUE_FIELDS 3

/** The JSON key of venue field `field` in info.venue (and in its source/line objects): "wifi_name",
 * "name", "url"; "?" for any other number. */
const char *hub_api_venue_key(int field);

/** info.venue.source.<key>: "default" (DEFAULT), "control.ini" (SET), "invalid" (INVALID); "?" for any
 * other number. */
const char *hub_api_venue_source_name(int src);

/* ------------------------------------------------------------------------- */
/* Phones listening: direct copies to each phone (control-api.md "Phones      */
/* listening", ADR-0014). Added 2026-09-30.                                   */
/* ------------------------------------------------------------------------- */

/*
 * info.direct carries sdstore's hub_storage_direct_t with the build's defaults filled in, status.direct
 * p4-mcast's net_mcast_stats_t.direct_* (hub_ctl_get_direct_setting(), hub_ctl_get_direct()). hub_api
 * depends on neither, so it takes their numbers: key = hub_storage_direct_key_t (0 on, 1 max_copies,
 * 2 frames), src = hub_storage_venue_src_t (0 DEFAULT, 1 SET, 2 INVALID: hub_api_venue_source_name());
 * hub_ctl.c checks at build time that the numbers match.
 */
#define HUB_API_DIRECT_KEYS 3

/** The JSON key of setting `key` in info.direct (and in its source/line objects): "on", "max_copies",
 * "frames"; "?" for any other number. */
const char *hub_api_direct_key(int key);

/** info.direct: the direct-copies setting the hub works with, and where each value came from. */
typedef struct {
    bool on;                          /* the file's value, else the build's default */
    uint16_t max_copies;              /* the cap: the file's value, else the build's cap; never 0 */
    uint8_t frames;                   /* 20 ms frames per packet at most: the file's, else the build's; never 0 */
    uint8_t src[HUB_API_DIRECT_KEYS]; /* per key: 0 default (the build's), 1 control.ini, 2 invalid (the build's) */
    int line[HUB_API_DIRECT_KEYS];    /* the control.ini line of a control.ini or invalid value, else 0 */
} hub_api_direct_setting_t;

/**
 * The setting in use from what control.ini sets (hub_storage_direct_t: file_on, file_max_copies and
 * file_frames count only where src[key] is 1 = SET; src and line by key) and the build's defaults
 * (CONFIG_HUB_MCAST_DIRECT, _MAX_COPIES, _FRAMES): a key that is not set, or whose value was refused,
 * takes the build's. A src outside 0..2 counts as invalid; src or line NULL = nothing set.
 */
void hub_api_direct_resolve(bool file_on, unsigned file_max_copies, unsigned file_frames,
                            const int src[HUB_API_DIRECT_KEYS], const int line[HUB_API_DIRECT_KEYS], bool build_on,
                            unsigned build_cap, unsigned build_frames, hub_api_direct_setting_t *out);

/** status.direct: the phones with a direct copy now, and the counters since the start. */
typedef struct {
    bool on;                                      /* copies are offered now (the setting as the sender applied it) */
    uint16_t port;                                /* the hub's UDP port (a=x-direct); 0 while off */
    uint16_t copies;                              /* phones listening now */
    uint16_t peak;                                /* most at once since direct copies were turned on */
    uint16_t cap;                                 /* most the hub gives at once; 0 until they were on once */
    bool full;                                    /* hub_api_direct_full(): more phones are refused */
    uint16_t per_broadcast[SHOW_MAX_BROADCASTS];  /* phones per broadcast, profile order: per language */
    uint32_t accepted;                            /* copies started */
    uint32_t refused;                             /* requests refused, for any reason */
    uint32_t refused_full;                        /* ... of them because the cap was reached */
    uint32_t expired;                             /* copies that ended without a goodbye (8 s without a renew) */
    uint32_t send_errors;                         /* copy packets the network stack did not take */
} hub_api_direct_t;

/** status.direct.full: on, a cap, and as many copies as the cap. */
bool hub_api_direct_full(bool on, unsigned copies, unsigned cap);

/**
 * status.direct as one line for the operator (the screen, hubctl): "Phones listening: 37 (most 52, room
 * for 100).", "Phones listening: 100 of 100: full; more phones play the shared stream.", "Phone copies
 * are off." Returns buf (80 bytes hold every line).
 */
const char *hub_api_direct_text(const hub_api_direct_t *d, char *buf, size_t len);

/* profile_save, profile_delete and profile_apply on a card that failed a write this boot
 * (status.microsd.read_only; docs/storage.md "A card that cannot be written"): NO_CARD with this message. */
#define HUB_API_CARD_READ_ONLY_TEXT \
    "The microSD card cannot be written (faulty card?): nothing is saved on it; replace the card."

/* ------------------------------------------------------------------------- */
/* The presentation time (control-api.md "Presentation time", ADR-0015).     */
/* Added 2026-10-01.                                                          */
/* ------------------------------------------------------------------------- */

/* The on-air confirmation of a profile change that moves T (HUB_API_IMPACT_SYNC). */
#define HUB_API_SYNC_CONFIRM_TEXT                                                                   \
    "Applying moves the presentation time: every listener's sound jumps, and the sound is off the " \
    "picture until the show runner starts again."

/* Where a path's latency comes from (status.presentation.<path>.source; added 2026-10-24). */
typedef enum {
    HUB_API_PATH_ESTIMATE = 0, /* audio_hub's built-in estimate */
    HUB_API_PATH_MEASURED,     /* set by auracast_latency or kit.ini */
    HUB_API_PATH_REPORTED,     /* set by the hub's own part (the local output's monitor_out) */
} hub_api_path_source_t;

/* One path of status.presentation (added 2026-10-24, from audio_hub_get_presentation()). */
typedef struct {
    uint32_t latency_us; /* the path's latency in use (USB input -> sound) */
    hub_api_path_source_t source;
    bool stored;         /* auracast: kit.ini holds latency_us (false for the estimate, or a failed write) */
    uint32_t delay_us;   /* the delay added now: T - latency in whole frames; 0 while T is off or the path is slow */
    uint32_t late_us;    /* latency - T when the path is slower than T, else 0 */
} hub_api_path_t;

/** status.presentation: the presentation time the hub applies now (hub_ctl_get_presentation()). Fields
 *  may be added at the end. */
typedef struct {
    uint16_t presentation_ms; /* T held now, 0 = off; normally the live profile's presentation_ms */
    uint16_t announced_ms;    /* P the phone streams announce (a=x-presentation), 0 = not announced */
    /* Added 2026-10-24 (the Auracast chain): written only with paths true (false: a hub_ctl before them). */
    bool paths;
    hub_api_path_t auracast;  /* AUDIO_HUB_PATH_AURACAST */
    hub_api_path_t local;     /* AUDIO_HUB_PATH_LOCAL */
    bool changing;            /* a crossfade to new delays is still running */
} hub_api_presentation_t;

/* ------------------------------------------------------------------------- */
/* Now playing: the Show Player's report (control-api.md "Now playing",       */
/* ADR-0017). Added 2026-10-02. src/hub_api_np.c.                             */
/* ------------------------------------------------------------------------- */

/* Byte limits of the report's texts (UTF-8, without the NUL). A longer text is cut on a character
 * boundary (hub_api_utf8_cut()); an id or a time that breaks its rule is refused. */
#define HUB_API_NP_SHOW_MAX   64  /* show */
#define HUB_API_NP_TITLE_MAX  128 /* title, next_title, alarm */
#define HUB_API_NP_ID_MAX     40  /* item_id: [A-Za-z0-9_-]{1,40} */
#define HUB_API_NP_AT_MAX     8   /* next_at: "HH:MM" or "HH:MM:SS" */
#define HUB_API_NP_CLOCK_MAX  23  /* clock: "YYYY-MM-DDTHH:MM:SS" with optional ".f" to ".fff" */
#define HUB_API_NP_ORIGIN_MAX 95  /* hub_api_who_text(): "lan " + 40-byte address + " " + 40-byte client */

#define HUB_API_NP_TIME_MAX_MS 86400000u /* position_ms, duration_ms, out_ms, |countdown_ms|: 24 h */
#define HUB_API_NP_ITEMS_MAX   999u
#define HUB_API_NP_FPS_MAX     300u      /* fps 1..300 (0 = unknown) */
#define HUB_API_NP_STALE_MS    5000u     /* no report for longer: stale (and the position stops moving) */
#define HUB_API_NP_RATE_PER_S  2u        /* reports a second per sender, on average ... */
#define HUB_API_NP_BURST       4u        /* ... with bursts of this many */
#define HUB_API_NP_SENDERS     4         /* senders whose rate the hub follows (the least recent one is forgotten) */
#define HUB_API_NP_JOURNAL_LEN 256       /* one as-run journal line, with a 60-byte title and the origin */

#define HUB_API_NP_BUSY_TEXT "Now playing: at most 2 reports a second from one sender."

/** status.now_playing.state. OFF only in a report (the player closes): the hub then holds none (no field). */
typedef enum {
    HUB_API_NP_OFF = 0,
    HUB_API_NP_PLAYING,
    HUB_API_NP_PAUSED,
    HUB_API_NP_STOPPED,  /* stopped to black: no film */
    HUB_API_NP_HOLDING,  /* the holding picture */
    HUB_API_NP_BLACKOUT, /* BLACKOUT over a film; running = the film plays on (the sound on) */
    HUB_API_NP_ARMED,    /* a film on its first frame for a timed start: countdown_ms */
} hub_api_np_state_t;

#define HUB_API_NP_STATES 7

/** "off", "playing", "paused", "stopped", "holding", "blackout", "armed" ("?" if out of range). */
const char *hub_api_np_state_name(int state);

/** One report, checked (hub_api_np_parse()). Texts are NUL-terminated, "" = not sent. */
typedef struct hub_api_np_report {
    uint8_t state;         /* hub_api_np_state_t */
    bool running;          /* the position moves: PLAYING, or BLACKOUT with the field running=1 */
    uint16_t item;         /* 1..items, 0 = none */
    uint16_t items;        /* the playlist's count, 0..999 */
    uint32_t position_ms;  /* media time, 0..HUB_API_NP_TIME_MAX_MS */
    uint32_t duration_ms;  /* 0 = unknown */
    uint32_t out_ms;       /* the out point, 0 = none: the remaining time counts to it */
    uint32_t fps_milli;    /* frame rate x 1000 (25000, 23976, 29970), 0 = unknown */
    int32_t countdown_ms;  /* ARMED: ms to the timed start, negative = late; 0 in the other states */
    char show[HUB_API_NP_SHOW_MAX + 1];
    char item_id[HUB_API_NP_ID_MAX + 1]; /* "" = no item */
    char title[HUB_API_NP_TITLE_MAX + 1];
    char next_title[HUB_API_NP_TITLE_MAX + 1]; /* "" = no next item */
    char next_at[HUB_API_NP_AT_MAX + 1];       /* "" = after this one */
    char alarm[HUB_API_NP_TITLE_MAX + 1];      /* "" = none */
    char clock[HUB_API_NP_CLOCK_MAX + 1];      /* the player's clock when sent, "" = not sent */
    /* Added 2026-10-07 (captions, ADR-0026; control-api.md "The film position"): where the film's sample went. */
    uint32_t film;         /* the cue lists' film number, 0 = none */
    uint32_t epoch;        /* the PCM tap's card stream (ADR-0023), 0 = unknown: placed by arrival */
    uint64_t usb_pos;      /* the USB position of the sample at position_ms (with epoch only) */
    uint32_t rate;         /* film ms per ms of sound, 16.16 fixed point (65536 = normal) */
    uint8_t reason;        /* hub_api_cc_reason_t: why it was sent now (tick, seek, ...) */
} hub_api_np_report_t;

/** The transport's field lookup: the decoded value of form field `key`, or NULL when it was not sent. */
typedef const char *(*hub_api_np_field_fn)(void *ctx, const char *key);

/**
 * Read and check the fields of one now_playing request (control-api.md "The report") through `get`:
 * defaults for the fields not sent, texts cut to their byte limits on a character boundary with
 * control characters as spaces, the rules of the table; fields the hub does not know are never asked
 * for (ignored). HUB_API_ERR_BAD_ARG with *field (the field's name, a static string) and the rule in
 * msg ("state: playing, paused, stopped, holding, blackout, armed or off"); *out is then not usable.
 * field and msg may be NULL.
 */
hub_api_err_t hub_api_np_parse(hub_api_np_report_t *out, hub_api_np_field_fn get, void *ctx, const char **field,
                               char *msg, size_t len);

/**
 * Copy src into dst (cap bytes with the NUL) as display text: at most cap - 1 bytes, cut before the
 * first character that does not fit (never inside one), control characters (below 0x20, and 0x7F) as
 * spaces. false, with dst "", when src (all of it) is not valid UTF-8. NULL src copies "".
 */
bool hub_api_utf8_cut(char *dst, size_t cap, const char *src);

/** One sender's rate (a token bucket). */
typedef struct {
    uint32_t key;     /* a hash of the sender's origin text; 0 = free */
    uint32_t tokens;  /* thousandths of a report, at most HUB_API_NP_BURST * 1000 */
    uint64_t last_ms; /* when tokens were last counted */
} hub_api_np_sender_t;

/** What the hub keeps (hub_ctl holds one under its lock; RAM only). Zero it with hub_api_np_init(). */
typedef struct {
    bool have;                                     /* a report is held: false before the first and after off */
    bool stale_noted;                              /* hub_api_np_tick() saw it go stale (journaled) */
    hub_api_np_report_t r;                         /* the last report taken */
    uint64_t at_ms;                                /* when it was taken (the hub's clock) */
    char origin[HUB_API_NP_ORIGIN_MAX + 1];        /* who sent it */
    char other[HUB_API_NP_ORIGIN_MAX + 1];         /* the sender it replaced, "" = none */
    uint64_t other_ms;                             /* ... and when that one last reported */
    char started[HUB_API_NP_ID_MAX + 1];           /* the item that started and did not end, "" = none */
    uint32_t reports;                              /* reports taken since the start */
    uint32_t changes;                              /* item, state, running, alarm, next, show, origin, stale, off */
    hub_api_np_sender_t senders[HUB_API_NP_SENDERS];
} hub_api_np_t;

void hub_api_np_init(hub_api_np_t *np);

/** The as-run journal lines of one step (0, 1 or 2), without the time, e.g.
 *  "now_playing lan 192.168.50.20 show-player/0.9: start 1/5 opening \"Opening film\" at 0:00:00". */
typedef struct {
    int n;
    char line[2][HUB_API_NP_JOURNAL_LEN];
} hub_api_np_journal_t;

/**
 * Take one report from `origin` (hub_api_who_text() of who sent it) at now_ms (the hub's ms clock):
 *  - beyond HUB_API_NP_RATE_PER_S a second from this origin (bursts of HUB_API_NP_BURST):
 *    HUB_API_ERR_BUSY with *retry_after_ms, nothing else changes;
 *  - else HUB_API_OK: the report replaces the last one (the newest sender wins); state OFF clears it.
 * *changed: the item, the state, running, the alarm, the next item, the show, the sender (when no
 * other sender reported in the last 5 s) changed, or the report came back after it was stale, or OFF:
 * send the now_playing event now. Never for a report that only moves the position or the clock.
 * jl gets the as-run lines (start, end, state changes; control-api.md "Events, RAM and the journal").
 * changed, retry_after_ms and jl may be NULL.
 */
hub_api_err_t hub_api_np_report(hub_api_np_t *np, const char *origin, const hub_api_np_report_t *rep,
                                uint64_t now_ms, bool *changed, uint32_t *retry_after_ms, hub_api_np_journal_t *jl);

/**
 * Note that the report went stale (no report for more than HUB_API_NP_STALE_MS): true once per stale
 * spell, with the journal line "... not reporting (no report for 5 s)" in jl (may be NULL) and a change
 * counted. Call it twice a second (hub_ctl's control task). hub_api_np_view() does not depend on it.
 */
bool hub_api_np_tick(hub_api_np_t *np, uint64_t now_ms, hub_api_np_journal_t *jl);

/** status.now_playing at now_ms. */
typedef struct {
    hub_api_np_report_t r;                        /* the last report, position_ms and countdown_ms moved on */
    char origin[HUB_API_NP_ORIGIN_MAX + 1];
    char other_origin[HUB_API_NP_ORIGIN_MAX + 1]; /* another sender in the last 5 s, "" = null */
    uint32_t age_ms;                              /* since the report was taken */
    bool stale;                                   /* age_ms > HUB_API_NP_STALE_MS */
    bool remaining_known;                         /* an item and an end (out_ms, else duration_ms): remaining_ms */
    uint32_t remaining_ms;                        /* the end minus position_ms, never below 0 */
    uint32_t reports;                             /* reports taken since the start */
    uint32_t changes;                             /* counts every change that sends the event (also going
                                                     stale, even before hub_api_np_tick() saw it): an event
                                                     task sends `event: now_playing` when it differs */
} hub_api_np_view_t;

/**
 * Fill *out with status.now_playing at now_ms: while running the position moves on by the hub's clock
 * (at most HUB_API_NP_STALE_MS past the report, never past the end: out_ms, else duration_ms), and
 * ARMED's countdown counts down the same way. false (and *out zeroed but `changes` and `reports`)
 * when no report is held: status.now_playing is absent (clients read absent and null alike).
 */
bool hub_api_np_view(const hub_api_np_t *np, uint64_t now_ms, hub_api_np_view_t *out);

/**
 * The timecode at media time position_ms: "HH:MM:SS:FF", non-drop, as the Show Player counts it
 * (frame = floor(position x rate + 0.001), labelled with the nominal rate: 24 for 23.976, 30 for 29.97,
 * 60 for 59.94; those three are the exact 1000/1001 rates); "HH:MM:SS" when fps_milli is 0. Returns buf
 * (12 bytes hold it below 100 h).
 */
const char *hub_api_np_timecode(uint32_t position_ms, uint32_t fps_milli, char *buf, size_t len);

/** "H:MM:SS" of ms (the journal's positions, a remaining time): "0:04:46", "1:32:00". Returns buf. */
const char *hub_api_np_hms(uint32_t ms, char *buf, size_t len);

/* The film title on phones (control-api.md "The film title on phones"; p4-mcast's net_mcast_set_title()).
 * Added 2026-10-02. */

#define HUB_API_NP_TITLE_KEEP_MS 60000u /* not reporting: the last title stays this long after the last report */

/**
 * The title the phones' announcements carry at now_ms: the item's title of the last report while it is
 * playing, paused, blackout or armed with an item (item_id and title not empty), also while the report
 * is stale up to HUB_API_NP_TITLE_KEEP_MS after it; else "" (stopped, holding, off, no item, nothing
 * reported). Points into np (valid while np is not changed) or at a static "". At most
 * HUB_API_NP_TITLE_MAX bytes, cut as the report was.
 */
const char *hub_api_np_phone_title(const hub_api_np_t *np, uint64_t now_ms);

/** The title last handed to net_mcast_set_title(): zero it at the start ("" = net_mcast's default, none). */
typedef struct {
    char title[HUB_API_NP_TITLE_MAX + 1];
} hub_api_np_title_t;

/**
 * Follow hub_api_np_phone_title(): true when it differs from t->title, which then holds the new one
 * ("" = none): hand t->title to net_mcast_set_title() now. false: nothing to do (also for the same
 * title from another item or another sender). Call it from one task (hub_ctl's control task).
 */
bool hub_api_np_title_follow(hub_api_np_title_t *t, const hub_api_np_t *np, uint64_t now_ms);

/* ---- Names between films in show mode (U16, our decision of 2026-10-05; control-api.md "Guards",
 * "Phone-only streams" > "Applying"). Added 2026-10-05. A reload or apply in SHOW is allowed only when it
 * changes names alone and nothing plays; then it is confirmed as on air. ---- */

#define HUB_API_SHOW_QUIET_MS     2000u    /* the USB input silent at least this long */
#define HUB_API_SHOW_SOUND_DBFS   (-60.0f) /* a held peak at or above this on any USB channel is sound */
#define HUB_API_SHOW_ARMED_MIN_MS 10000    /* an armed film this close to its timed start counts as playing */

typedef enum {
    HUB_API_SHOW_NAMES_OK = 0,   /* allowed (with the on-air confirmation) */
    HUB_API_SHOW_NAMES_NOT_ONLY, /* the profile changes more than names, languages and program info, and since
                                    2026-10-06 the film's audio plan (hub_api_profile_plan_only()) */
    HUB_API_SHOW_NAMES_FILM,     /* the Show Player reports a film playing (or starting within 10 s) */
    HUB_API_SHOW_NAMES_SOUND,    /* the USB input was not silent for HUB_API_SHOW_QUIET_MS */
} hub_api_show_names_t;

/**
 * True when neu differs from the live profile old only in the name, lang and program_info of broadcasts
 * and phone-only streams: neu with old's texts (and old's mode: in show mode the file's mode is not taken,
 * the caller keeps the live one) put back has no impact (hub_api_profile_impact() == 0; the show's name,
 * every route, key and group the same; the other card's routes and the keys of broadcasts or streams
 * off in both may differ, as nothing hears them).
 */
bool hub_api_profile_names_only(const show_profile_t *old, const show_profile_t *neu, uint8_t in_channels);

/** True when the USB input carries sound: a stream runs and a channel's held peak is at or above
 *  HUB_API_SHOW_SOUND_DBFS. hold_dbfs has `channels` entries (audio_hub_stats_t.hold_dbfs). */
bool hub_api_usb_sound(bool stream_running, const float *hold_dbfs, int channels);

/** When the USB input last carried sound; zero = none since the start. One writer (the control task). */
typedef struct {
    bool heard;
    uint64_t last_ms;
} hub_api_quiet_t;

/** Note one sample at now_ms (sound: hub_api_usb_sound()). */
void hub_api_quiet_feed(hub_api_quiet_t *q, uint64_t now_ms, bool sound);

/** How long the input has been silent at now_ms: since the last sound, or now_ms when none since the start. */
uint64_t hub_api_quiet_ms(const hub_api_quiet_t *q, uint64_t now_ms);

/**
 * The show-mode rule for a reload or apply of neu: names and the film's audio plan only
 * (hub_api_profile_plan_only(); names only, hub_api_profile_names_only(), before 2026-10-06), then the
 * Show Player's report (np at now_ms; NULL = none held): no report, off, stopped, holding, or armed with
 * at least HUB_API_SHOW_ARMED_MIN_MS to its start; a stale report counts by its last state), then
 * quiet_ms >= HUB_API_SHOW_QUIET_MS. The first rule that fails.
 */
hub_api_show_names_t hub_api_show_names_check(const show_profile_t *old, const show_profile_t *neu, uint8_t in_channels,
                                              const hub_api_np_t *np, uint64_t now_ms, uint64_t quiet_ms);

/** The SHOW_MODE answer's `rule`: "names_only", "film", "sound" ("" for OK). */
const char *hub_api_show_names_rule(hub_api_show_names_t r);

/** The SHOW_MODE answer's message for a refused rule ("" for OK; under 128 bytes, hub_ctl_result_t.message),
 *  e.g. "Show mode is on: names change only between films, and the USB input carries sound." */
const char *hub_api_show_names_text(hub_api_show_names_t r);

/* ------------------------------------------------------------------------- */
/* The film audio plan and laptop-encoded streams (control-api.md "Film audio */
/* plan and laptop-encoded streams", ADR-0023, ADR-0025). Added 2026-10-06.   */
/* ------------------------------------------------------------------------- */

/**
 * The plan rule in show mode (ADR-0025 point 1): hub_api_profile_names_only(), and also the phone-only
 * streams switched on or off (a stream that starts or stops brings its route; a stream on before and
 * after keeps it, and every phone-only stream on before or after keeps its group), and, once the profile
 * has them (contract/show-profile-plan), [multicast] hub_encode_max and quality and [show] ui_lang.
 * Broadcasts on or off, routes of streams that stay on, groups, T and everything else are still more.
 * hub_api_show_names_check() uses it for its first rule since 2026-10-06. Since 2026-11-04 (the hall's own
 * pair, SHOW_HAS_LINE_OUT) every [line_out] key is the plan's too, level_db included: between films only.
 */
bool hub_api_profile_plan_only(const show_profile_t *old, const show_profile_t *neu, uint8_t in_channels);

/** The `rule` of a reload or apply taken in show mode: "names" (hub_api_profile_names_only()) or "plan". */
const char *hub_api_show_taken_rule(const show_profile_t *old, const show_profile_t *neu, uint8_t in_channels);

/* The hub's phone streams: the broadcasts' 1..4 (index 0..3), then the phone-only ones 5.. (index 4..). */
#define HUB_API_STREAMS (SHOW_MAX_BROADCASTS + SHOW_MAX_PHONE_STREAMS)
/* ... all of them since 2026-10-07 (ADR-0020's sixteen versions): 1..4 broadcasts, 5..16 = [phone.1..12] */
#define HUB_API_STREAMS_ALL (SHOW_MAX_BROADCASTS + SHOW_MAX_PHONE_STREAMS_ALL)

/** A stream's source (status.multicast.*[].source); the numbers of net_proto's np_laptop_source_t. */
typedef enum {
    HUB_API_SOURCE_OFF = 0, /* not sent now */
    HUB_API_SOURCE_HUB,     /* encoded by the hub */
    HUB_API_SOURCE_LAPTOP,  /* sent from the laptop's frames */
    HUB_API_SOURCE_NONE,    /* should come from the laptop, nothing usable: quiet */
    HUB_API_SOURCE_ENCODER, /* (added 2026-10-25, ADR-0035) encoded by the encoder card (the second P4): "encoder" */
} hub_api_stream_source_t;

/** A stream's health (.health); the numbers of net_proto's np_laptop_health_t. */
typedef enum {
    HUB_API_HEALTH_OK = 0,
    HUB_API_HEALTH_WAITING,  /* no laptop frames yet, or after BYE */
    HUB_API_HEALTH_LATE,     /* laptop frames after their send time in the last second */
    HUB_API_HEALTH_MISSING,  /* no usable laptop frame for the timeout */
    HUB_API_HEALTH_UNMAPPED, /* the laptop's card stream is not placed on the hub's USB stream */
    HUB_API_HEALTH_OVERLOAD, /* the hub's encoder missed its deadline, or the stream was handed for it */
} hub_api_stream_health_t;

/** "off", "hub", "laptop", "none", "encoder" ("?" outside). */
const char *hub_api_stream_source_name(int source);

/** "ok", "waiting", "late", "missing", "unmapped", "overload" ("?" outside). */
const char *hub_api_stream_health_name(int health);

/** One stream's source and health (hub_api_stream_source_t, hub_api_stream_health_t). */
typedef struct {
    uint8_t source;
    uint8_t health;
} hub_api_stream_src_t;

/** info.laptop_input: not secret. accepts false: port and hub_encode_max 0. */
typedef struct {
    bool accepts;           /* the hub takes laptop frames now */
    uint16_t port;          /* UDP, CONFIG_HUB_MCAST_LAPTOP_PORT */
    uint8_t hub_encode_max; /* K in force */
} hub_api_laptop_input_t;

/** GET /api/v1/laptop-input: the key as 32 lowercase hex digits. Secret: never logged or journaled. */
typedef struct {
    uint16_t port;
    uint8_t hub_encode_max;
    char key[33];
} hub_api_laptop_key_t;

/** The 16 key bytes as 32 lowercase hex digits and a NUL. Returns out. */
const char *hub_api_laptop_key_hex(const uint8_t key[16], char out[33]);

/** status.multicast.laptop. All false / 0 while the input is off. */
typedef struct {
    bool on;                /* the input port is open */
    bool present;           /* an authentic message from the laptop in the last 3 s */
    bool placed;            /* its card stream is placed on the hub's USB stream */
    bool hub_overload;      /* alarm: the hub's encoder misses its deadline, nothing could be handed */
    uint8_t hub_encode_max; /* K in force */
    uint8_t capacity;       /* streams the hub could encode now with margin, 0 = not measured */
    uint32_t handoffs;      /* hub streams handed to the laptop on overload */
    uint32_t quiet_streams; /* bit i: stream i+1 should come from the laptop and is quiet */
} hub_api_laptop_t;

/** status.plan.laptop */
typedef enum {
    HUB_API_LAPTOP_OFF = 0,  /* no laptop input */
    HUB_API_LAPTOP_WAITING,  /* on, nothing heard in 3 s */
    HUB_API_LAPTOP_UNMAPPED, /* heard, its frames cannot be placed */
    HUB_API_LAPTOP_OK,       /* heard and placed */
} hub_api_laptop_state_t;

/** The laptop's state from the input's flags. */
hub_api_laptop_state_t hub_api_laptop_state(bool on, bool present, bool placed);

/** "off", "waiting", "unmapped", "ok" ("?" outside). */
const char *hub_api_laptop_state_name(int state);

/** status.plan.reason: why the hub's encoders run their bitrate. */
typedef enum {
    HUB_API_PLAN_BUILD = 0, /* this firmware's fixed rate (no quality steps yet) */
    HUB_API_PLAN_CPU,       /* ADR-0025's step for the number of hub-encoded streams */
    HUB_API_PLAN_AIRTIME,   /* the airtime guard lowered it */
    HUB_API_PLAN_FORCED,    /* [multicast] quality is a number */
} hub_api_plan_reason_t;

/** "build", "cpu", "airtime", "forced" ("?" outside). */
const char *hub_api_plan_reason_name(int reason);

/** status.plan.quality: "auto" for 0, "64", "96", "128" (the INI text; "?" for another number). */
const char *hub_api_plan_quality_name(unsigned quality_kbps);

/** status.plan */
typedef struct {
    uint8_t streams;        /* sent now: any source but off */
    uint8_t planned;        /* asked for by the live profile (hub_api_plan_planned()) */
    uint8_t hub_encoded;    /* of streams: source hub */
    uint8_t laptop_encoded; /* ... laptop */
    uint8_t quiet;          /* ... none */
    uint16_t bitrate_kbps;  /* the hub's encoders now */
    uint8_t complexity;
    uint16_t quality_kbps;  /* the profile's [multicast] quality: 0 = auto */
    uint8_t reason;         /* hub_api_plan_reason_t */
    uint8_t laptop;         /* hub_api_laptop_state_t */
} hub_api_plan_t;

/**
 * status.plan's end fields of 2026-10-25 (ADR-0035, control-api.md "The encoder card in the plan"). A struct of
 * its own: hub_api_plan_t keeps its fields, so positional initializers of it stay valid. All 0 = none.
 */
typedef struct {
    uint8_t card_encoded;  /* of plan.streams: source encoder (the encoder card) */
    uint16_t card_kbps;    /* the bitrate asked of the card's encoders, 0 = not reported */
    uint8_t air_rate_mbps; /* the access points' multicast rate the airtime guard estimates at, 0 = not reported */
    /* Added 2026-10-26 (control-api.md "The airtime guard in the plan"): the guard's state, so the apps need no copy
     * of it. All 0 = not reported. */
    uint16_t air_permille; /* the plan's multicast airtime after the guard, per mille of the channel (354 = 35.4 %) */
    bool air_over;         /* still above the limit at 64 kbit/s with single send: nothing left to lower */
    uint32_t air_since_ms; /* hub uptime (ms) when air_over last changed, 0 = not reported or never changed */
} hub_api_plan_card_t;

/** Count streams, hub_encoded, laptop_encoded and quiet from n sources (other fields untouched). A stream of source
 *  encoder counts into streams only (hub_api_plan_count_card() counts it apart). */
void hub_api_plan_count(const hub_api_stream_src_t *src, int n, hub_api_plan_t *plan);

/** hub_api_plan_count() and card->card_encoded = the streams of source encoder (card_kbps, air_rate_mbps untouched). */
void hub_api_plan_count_card(const hub_api_stream_src_t *src, int n, hub_api_plan_t *plan, hub_api_plan_card_t *card);

/** The phone streams the profile asks for: its enabled broadcasts and phone-only streams when the phone
 *  streams are on (phone_streams_on: [multicast] enabled, or a build that forces them on), else 0. */
uint8_t hub_api_plan_planned(const show_profile_t *p, bool phone_streams_on);

/**
 * status.plan.text, the operator's line: "No phone streams." / "4 phone streams - 128 kbit/s (by stream
 * count)." / "9 phone streams - 64 kbit/s (airtime guard); 4 by the hub, 5 by the laptop." / "8 phone
 * streams - 128 kbit/s (by stream count); 4 by the hub, 4 quiet: no laptop frames." Reasons: "by stream
 * count", "airtime guard", "set in the profile", "this firmware's fixed rate". Returns buf (128 bytes hold
 * every line a hub makes). Same as hub_api_plan_text_card() without a card.
 */
const char *hub_api_plan_text(const hub_api_plan_t *plan, char *buf, size_t len);

/**
 * The same line with the encoder card's share (added 2026-10-25, card may be NULL = none): "16 phone streams -
 * 128 kbit/s (by stream count); 16 by the encoder card." Once card->card_encoded is not 0 the "by ..." parts name
 * only the kinds that have streams, in the order hub, laptop, encoder card, quiet ("8 by the hub, 8 by the
 * encoder card"). The bitrate shown is card->card_kbps while the hub encodes no stream and the card some (and
 * card_kbps is not 0), else plan->bitrate_kbps. The line with all four kinds is 139 bytes (a laptop and the card
 * do not send in the same film): give it 160 bytes to see it whole; a 128 byte buffer cuts it, with the NUL.
 */
const char *hub_api_plan_text_card(const hub_api_plan_t *plan, const hub_api_plan_card_t *card, char *buf, size_t len);

/** status.multicast.encoder.state (added 2026-10-25, ADR-0035): what the apps may plan with. */
typedef enum {
    HUB_API_ENCODER_ABSENT = 0,  /* no card: this build has none, it never registered, or nothing was ever heard */
    HUB_API_ENCODER_IDENTIFYING, /* hub_enc registered or its link is up, the card does not carry streams yet */
    HUB_API_ENCODER_UP,          /* adopted: the card encodes the streams it has a feed for */
    HUB_API_ENCODER_LOST,        /* it carried streams and went (link down, unregistered, frames timed out) */
} hub_api_encoder_state_t;

/** "absent", "identifying", "up", "lost" ("?" outside). */
const char *hub_api_encoder_state_name(int state);

/** The state from net_mcast_stats_t: encoder_registered, encoder_up, encoder_adopted, encoder_losses.
 *  adopted -> up; else losses > 0 and not up -> lost; else registered or up -> identifying; else absent. */
hub_api_encoder_state_t hub_api_encoder_state(bool registered, bool up, bool adopted, uint32_t losses);

/** status.multicast.encoder, at the very end of status.multicast; written only when info.features.encoder_card. */
typedef struct {
    uint8_t state;          /* hub_api_encoder_state_t */
    uint8_t channels;       /* streams the card gets sound for: 16 (wide tap) or 8; 0 while absent */
    uint8_t streams;        /* streams sent from the card now (source encoder) */
    uint16_t kbps;          /* the bitrate asked of the card, 0 = none */
    uint16_t load_permille; /* the card's CPU load of the last second (0 = not up) */
    uint32_t losses;        /* times the card went since the hub started */
} hub_api_encoder_t;

/* ------------------------------------------------------------------------- */
/* Captions on phones (control-api.md "Captions on phones", ADR-0026; the     */
/* cue list and its limits: multicast.md "Captions on phones"). Added         */
/* 2026-10-07. src/hub_api_cc.c.                                              */
/* ------------------------------------------------------------------------- */

#define HUB_API_CC_SESSIONS    8       /* caption sessions 1..8 (NP_CAPTION_MAX_SESSIONS) */
#define HUB_API_CC_LIST_MAX    204800u /* a cue list's bytes at most (NP_CAPTION_LIST_MAX) */
#define HUB_API_CC_LIST_HDR    16      /* the list's header */
#define HUB_API_CC_CUE_HDR     12      /* a cue's header */
#define HUB_API_CC_CHUNK_MAX   8192u   /* an upload chunk's bytes (base64url: 10 923 characters) */
#define HUB_API_CC_LABEL_MAX   64      /* the menu label's bytes */
#define HUB_API_CC_LINE_MAX    200     /* a line's bytes */
#define HUB_API_CC_SPEAKER_MAX 32      /* a speaker's bytes */
#define HUB_API_CC_PIECE_DATA  992u    /* a carousel piece's data bytes: pieces = ceil(bytes / 992) */
#define HUB_API_CC_SHOW_MS_MAX 600000u /* a live cue's show_ms at most */
#define HUB_API_CC_RATE_ONE    65536u  /* rate 16.16: normal speed */
#define HUB_API_CC_RATE_MAX    524288u /* 8.0 */
#define HUB_API_CC_USB_POS_MAX 999999999999ULL

/* The message of a refused change (HUB_API_ERR_FILM_PLAYING, rule "film"). */
#define HUB_API_CC_FILM_TEXT "Captions change only between films: a film plays or starts within 10 s."

/** A session's kind (the list header's kind; live = a session without a list, only live cues, never in a list).
 *  HUB_API_CC_AD added 2026-10-29 (contract/p4-ctl-captions-ad): an audio description list (net_proto's
 *  NP_CAPTION_KIND_AD, multicast.md "Captions on phones"). */
typedef enum {
    HUB_API_CC_NONE = 0, HUB_API_CC_SUBTITLES = 1, HUB_API_CC_SDH = 2, HUB_API_CC_LIVE = 3, HUB_API_CC_AD = 4,
} hub_api_cc_kind_t;

/** "subtitles", "sdh", "live", "ad" ("?" for any other). */
const char *hub_api_cc_kind_name(int kind);

#define HUB_API_CC_CUE_DESCRIPTION 3u /* a cue list's cue kind "description": only in a list of kind HUB_API_CC_AD */

/** A cue's kind (caption_live `kind`): 0 dialogue, 1 sound, 2 music; 3 description (a describer's line: only in an
 *  AD list, never live; added 2026-10-29); "?" outside. */
const char *hub_api_cc_cue_kind_name(int kind);

/** status.captions.sessions[].air: 0 "waiting", 1 "on_air" ("?" outside). */
const char *hub_api_cc_air_name(int air);

/** now_playing `reason` (the timeline's reason numbers of multicast.md). */
typedef enum {
    HUB_API_CC_TICK = 0, HUB_API_CC_SEEK, HUB_API_CC_PAUSE, HUB_API_CC_PLAY, HUB_API_CC_FILM, HUB_API_CC_PLAY_NOW,
    HUB_API_CC_STOP,
} hub_api_cc_reason_t;

/** "tick", "seek", "pause", "play", "film", "play_now", "stop" ("?" outside). */
const char *hub_api_cc_reason_name(int reason);

/** The fields of caption_upload, caption_delete and caption_live (hub_api_req_t.cc). */
typedef struct hub_api_cc_req {
    uint8_t session;                 /* 1..8; 0 = all (caption_delete) */
    /* caption_upload */
    char label[HUB_API_CC_LABEL_MAX + 1];
    uint32_t size;                   /* the whole list's bytes */
    uint64_t hash;                   /* the list's hash (np_caption_list_hash()) */
    uint32_t offset;                 /* this chunk's first byte */
    const uint8_t *data;             /* the chunk, decoded into the caller's buffer */
    size_t data_len;
    /* caption_live (label too, for a session without a list) */
    char lang[4];                    /* "" = not sent */
    char speaker[HUB_API_CC_SPEAKER_MAX + 1];
    char line1[HUB_API_CC_LINE_MAX + 1];
    char line2[HUB_API_CC_LINE_MAX + 1];
    uint8_t cue_kind;                /* 0 dialogue, 1 sound, 2 music */
    uint32_t show_ms;                /* 0 = until the next live cue or a clear */
    bool clear;
} hub_api_cc_req_t;

/**
 * Read and check the fields of one caption action (control-api.md "Captions on phones") through `get` (the
 * now_playing field lookup); caption_upload's `data` (base64url, no padding) is decoded into buf (cap >=
 * HUB_API_CC_CHUNK_MAX). HUB_API_ERR_BAD_ARG with *field and the rule in msg (e.g. "session: 1..8",
 * "hash: 16 hex digits", "data: base64url, at most 8192 bytes"); NOT_FOUND for a cmd that is not a caption
 * action. field and msg may be NULL.
 */
hub_api_err_t hub_api_cc_parse(hub_api_cmd_t cmd, hub_api_cc_req_t *out, uint8_t *buf, size_t cap,
                               hub_api_np_field_fn get, void *ctx, const char **field, char *msg, size_t len);

/** base64url (RFC 4648 section 5, no padding) of n bytes into out (cap >= 4 * ceil(n / 3) + 1 is enough), NUL
 *  ended; returns the length, or -1 when it does not fit. For the players' twins and the tests. */
int hub_api_b64url_encode(const uint8_t *in, size_t n, char *out, size_t cap);

/** The decoded bytes of base64url text s (no padding, no other characters) into out; -1 when s is not
 *  base64url or does not fit cap. */
int hub_api_b64url_decode(const char *s, uint8_t *out, size_t cap);

/** A list's header and cues as hub_api walks them (the structure; the text rules are net_proto's). */
typedef struct {
    uint8_t kind;          /* 1 subtitles, 2 sdh, 4 ad */
    char lang[4];
    uint32_t film;
    uint32_t cues;
    uint32_t first_ms;     /* the first cue's start, 0 without cues */
    uint32_t last_ms;      /* the last end */
} hub_api_cc_info_t;

/**
 * Walk a cue list: NULL when its structure is good (magic "ACU", version 1, lang a-z, kind 1, 2 or 4 (ad), film not
 * 0, count cues of the right lengths, end > start, starts in order, cue kind 0..2 (0..3 in an AD list: description),
 * line 1 not empty, nothing after the last cue), else the error's name of multicast.md ("size", "header", "truncated", "trailing", "times",
 * "order", "kind", "text") with its byte offset in *err_off. out may be NULL.
 */
const char *hub_api_cc_list_info(const uint8_t *list, size_t len, hub_api_cc_info_t *out, size_t *err_off);

/** The one unfinished upload (control-api.md "The upload"). Zero it, then set buf (cap >= HUB_API_CC_LIST_MAX). */
typedef struct {
    bool active;
    uint8_t session;
    char label[HUB_API_CC_LABEL_MAX + 1];
    uint32_t size;
    uint64_t hash;
    uint32_t received;     /* bytes taken so far */
    uint32_t last_offset;  /* the last chunk taken (its repeat is ok) */
    uint32_t last_len;
    uint8_t *buf;          /* the list so far */
    size_t cap;
} hub_api_cc_upload_t;

typedef enum {
    HUB_API_CC_CHUNK_TAKEN = 0, /* taken, more to come */
    HUB_API_CC_CHUNK_REPEAT,    /* the chunk just taken, again: nothing changes */
    HUB_API_CC_CHUNK_COMPLETE,  /* the list is complete in u->buf (u->size bytes): check it, then take it */
} hub_api_cc_chunk_t;

/**
 * Take one caption_upload chunk: offset 0 (re)starts the upload (session, label, size, hash), later chunks must
 * be the one expected (or the one just taken, the same bytes) with the same session, label, size and hash, and
 * every chunk but the last holds HUB_API_CC_CHUNK_MAX bytes. BAD_ARG with *field and msg ("offset: 16384", the
 * offset expected; "size: 16..204800"; "data: 8192 bytes, the last chunk the rest"; "session: as at offset 0").
 */
hub_api_err_t hub_api_cc_upload_chunk(hub_api_cc_upload_t *u, const hub_api_cc_req_t *rq, hub_api_cc_chunk_t *res,
                                      const char **field, char *msg, size_t len);

/**
 * The rule (control-api.md "The rule: captions never change during a film"): HUB_API_ERR_FILM_PLAYING when the
 * Show Player's report (np at now_ms; NULL = none) is playing, paused, blackout or armed under 10 s, unless the
 * report's film is known and is neither old_film (the session's list now, 0 = none) nor new_film (the new list,
 * 0 = a delete); else HUB_API_OK. Removing or setting nothing (both 0) is always OK.
 */
hub_api_err_t hub_api_cc_change_check(const hub_api_np_t *np, uint64_t now_ms, uint32_t old_film, uint32_t new_film);

/** status.captions.timeline: the film clock from the last report. */
typedef struct {
    uint32_t film;
    uint8_t state;         /* 0 stopped, 1 playing, 2 paused */
    uint32_t position_ms;  /* moved on by the hub's clock while it plays (hub_api_np_view()) */
    uint32_t rate;         /* 16.16 */
    bool approx;           /* no epoch: placed by arrival */
    bool stale;            /* no report for more than 5 s */
    uint8_t reason;        /* the last report's */
    uint32_t epoch;
    uint64_t usb_pos;
} hub_api_cc_timeline_t;

/** false when no report is held (timeline null). */
bool hub_api_cc_timeline(const hub_api_np_t *np, uint64_t now_ms, hub_api_cc_timeline_t *out);

/** "stopped", "playing", "paused" ("?" outside). */
const char *hub_api_cc_state_name(int state);

/* ---- The live profile to the phone streams (p4-ctl/plan-live, 2026-10-06): hub_ctl hands every profile
 * it takes to net_mcast (net_mcast_set_laptop() with K, then net_mcast_apply_profile()) and reports the
 * phone-only streams from net_mcast's stats. ---- */

/**
 * status.phone_streams[].air of a phone-only stream from net_mcast's state: off (not enabled in the live
 * profile), on_air (the phone streams run, the link is up, the stream is set up and not paused
 * (net_mcast_stats_t.phone_on) and did not fail to start (.start_failed)), else waiting.
 */
hub_api_phone_air_t hub_api_phone_air(bool enabled, bool running, bool link_up, bool sent, bool start_failed);

/**
 * K for net_mcast_set_laptop(): the profile's [multicast] hub_encode_max once show_profile has it
 * (contract/show-profile-plan), 0 = the build's (CONFIG_HUB_MCAST_HUB_ENCODE_MAX). 0 until then.
 */
uint8_t hub_api_profile_hub_encode_max(const show_profile_t *p);

/* ------------------------------------------------------------------------- */
/* The audio task's health (control-api.md "status.audio", ADR-0028 point 2). */
/* Added 2026-10-08.                                                          */
/* ------------------------------------------------------------------------- */

#define HUB_API_STALL_BEHIND_BLOCKS 199 /* fewer blocks a second: the task fell behind, every output broke up */

/** One block on record (audio_hub_stall_t, with its names). */
typedef struct {
    uint32_t block_us;
    uint32_t in_us, trim_us, route_us, taps_us, delay_us; /* its parts */
    uint32_t tap_us;          /* the slowest single tap callback in it */
    const char *cause;        /* audio_hub_stall_cause_name(): "none", "input", "trim", "router", "taps", "delay line" */
    const char *tap;          /* audio_hub_tap_kind_name(): "none", "raw", "feed", "local", "stream", ... */
    uint32_t at_ms;
} hub_api_block_t;

/** status.audio.stall */
typedef struct {
    hub_api_block_t worst;    /* the slowest block since start */
    hub_api_block_t now;      /* the slowest block of the last full 10 s window */
    uint16_t blocks_per_s;    /* 200 = real time */
    uint8_t load_pct;
    uint32_t behind_s;
    uint32_t slow_blocks, late_blocks;
    uint32_t held_max_us;
    bool lean;
    uint32_t lean_s;
    /* added 2026-11-05 (control-api.md "When the line is an alarm"): */
    bool followed; /* alarm is hub_api_stall_follow()'s; false (zero-filled) = the rule before: 1..198 is the alarm */
    bool alarm;    /* with followed: the hub is really behind real time now (status.audio.stall.alarm) */
} hub_api_stall_t;

/**
 * status.audio.stall.text, the operator's line: "Audio: on time, load 38 %; the slowest block took 116 ms (taps:
 * stream)." / while blocks_per_s is below HUB_API_STALL_BEHIND_BLOCKS (and not 0: nothing measured yet) and
 * hub_api_stall_alarm() "Audio: BEHIND real time (147 blocks a second): every output breaks up; cause taps: stream."
 * (the cause of the last 10 s, else of the slowest block), without the alarm (since 2026-11-05) the note "Audio: slow
 * for a moment (198 blocks a second); the output buffers covered it; cause router." / "Audio: not measured yet."
 * (blocks_per_s 0). The tap is named only for the cause taps. Returns buf (128 bytes hold every line).
 */
const char *hub_api_stall_text(const hub_api_stall_t *s, char *buf, size_t len);

/* ---- When the stall line is an alarm (control-api.md "When the line is an alarm", added 2026-11-05). ---- */

#define HUB_API_STALL_ALARM_MS 3000 /* a counter's growth counts this long; under 199 this long is behind */

/** The follower's state (hub_ctl's control task alone; zero-filled to start). */
typedef struct {
    bool started;
    uint32_t behind_s, late_blocks, underruns; /* the last reading's */
    bool grew;                                 /* one of them grew at grew_ms */
    uint64_t grew_ms;
    bool slow;                                 /* blocks_per_s is 1..198 since slow_ms, without a break */
    uint64_t slow_ms;
} hub_api_stall_follow_t;

/**
 * One reading of audio_hub's counters (twice a second): true = the alarm, i.e. blocks_per_s is 1..198 and either
 * behind_s, late_blocks or underruns (the USB input's and every bus's, summed) grew within HUB_API_STALL_ALARM_MS, or
 * blocks_per_s has been 1..198 for HUB_API_STALL_ALARM_MS or more since the first reading under 199. The first reading
 * only takes the counters (their values since start are not growth).
 */
bool hub_api_stall_follow(hub_api_stall_follow_t *f, uint64_t now_ms, uint16_t blocks_per_s, uint32_t behind_s,
                          uint32_t late_blocks, uint32_t underruns);

/** status.audio.stall.alarm: s->alarm when s->followed (and blocks_per_s 1..198), else blocks_per_s 1..198. */
bool hub_api_stall_alarm(const hub_api_stall_t *s);

/* ---- The kit's load and each stream's sound (control-api.md "status.load", ADR-0028 points 4-7). Added
 * 2026-10-08. ---- */

/** A stream's sound: net_mcast_sound_t's numbers (0 off, 1 active, 2 shared, 3 asleep, 4 not_sent). */
const char *hub_api_sound_name(int sound);

/** status.load */
typedef struct {
    uint8_t cycle_pct;          /* the sender's cycle in % of 20 ms, the last second */
    uint8_t margin_pct;
    uint8_t streams_with_sound, shared, asleep, not_sent;
    uint32_t lost;              /* stream frames due and not sent since the start */
    bool short_;                /* the last second was above the margin (`short` in the JSON) */
    bool saving;                /* this build shares and sleeps */
} hub_api_load_t;

/**
 * status.load.text, ADR-0028 point 7's line: "Kit load 35 %: 2 streams with sound, 1 shared, 1 asleep; 0 lost."
 * ("1 stream with sound"; "; 1 not sent" before the lost count when the governor shed some). Returns buf (96 bytes
 * hold every line).
 */
const char *hub_api_load_text(const hub_api_load_t *l, char *buf, size_t len);

/* ------------------------------------------------------------------------- */
/* Listeners: the phones' reports (control-api.md "Listeners", ADR-0034).     */
/* Added 2026-10-18; src/hub_api_lsn.c.                                       */
/* ------------------------------------------------------------------------- */

#define HUB_API_LSN_WINDOW_MS       10000u  /* a report's window: a phone reports every 10 s */
#define HUB_API_LSN_SILENT_MS       25000u  /* no report for this long: `silent` */
#define HUB_API_LSN_KEEP_MS         600000u /* forgotten this long after its last report */
#define HUB_API_LSN_PHONES_MAX      500u    /* the most phones the hub keeps */
#define HUB_API_LSN_LIST_DEFAULT    50u     /* GET /listeners without n */
#define HUB_API_LSN_LIST_MAX        200u    /* the largest n */
#define HUB_API_LSN_WORST           3u      /* phones in a stream's `worst` */
#define HUB_API_LSN_WORST_BEHIND_MS 40u     /* without loss, a phone this late or later may be in `worst` */
#define HUB_API_LSN_STREAMS         17u     /* stream numbers 0 (not sent by the hub) and 1..16 */
#define HUB_API_LSN_APP_MAX         15u     /* the app version's characters */
#define HUB_API_LSN_PPM_UNKNOWN     (-32768) /* clock_ppm10: not measured */

#define HUB_API_LSN_STREAM_ARG_TEXT "stream: 1..16"
#define HUB_API_LSN_N_ARG_TEXT      "n: 0..200"
#define HUB_API_LSN_OFF_BUILD_TEXT  "This hub's build has no phone streams: no listener reports."

/** `path`: how the sound came in the phone's last window (lsn_stats_t.path). */
typedef enum {
    HUB_API_LSN_PATH_NONE = 0,
    HUB_API_LSN_PATH_MULTICAST = 1,
    HUB_API_LSN_PATH_DIRECT = 2,
} hub_api_lsn_path_t;

/** `reason`: the REPORT's byte 18 (multicast.md "REPORT"): 1..8 the hub's last REFUSED / STOPPED code. */
typedef enum {
    HUB_API_LSN_REASON_NONE = 0, /* plays the direct copy */
    HUB_API_LSN_REASON_FULL = 1,
    HUB_API_LSN_REASON_NOT_LOCAL = 2,
    HUB_API_LSN_REASON_UNKNOWN_STREAM = 3,
    HUB_API_LSN_REASON_OFF = 4,
    HUB_API_LSN_REASON_VERSION = 5,
    HUB_API_LSN_REASON_ON_REQUEST = 6,
    HUB_API_LSN_REASON_EXPIRED = 7,
    HUB_API_LSN_REASON_REPLACED = 8,
    HUB_API_LSN_REASON_NO_OFFER = 16, /* the app's own states */
    HUB_API_LSN_REASON_APP_OFF = 17,
    HUB_API_LSN_REASON_ASKING = 18,
    HUB_API_LSN_REASON_NOT_ARRIVING = 19,
    HUB_API_LSN_REASON_NO_ANSWER = 20,
} hub_api_lsn_reason_t;

/** `timing`: the phone's presentation state (lsn_stats_t.pres_state 0..5). */
typedef enum {
    HUB_API_LSN_TIMING_OFF = 0,
    HUB_API_LSN_TIMING_ON_TIME,
    HUB_API_LSN_TIMING_LATE_WIFI,
    HUB_API_LSN_TIMING_LATE_OUTPUT,
    HUB_API_LSN_TIMING_MEASURING,
    HUB_API_LSN_TIMING_EARLY,
} hub_api_lsn_timing_t;

/** `clock`: the Inclusia clock as the phone measures it. */
typedef enum {
    HUB_API_LSN_CLOCK_UNKNOWN = 0,
    HUB_API_LSN_CLOCK_OK,
    HUB_API_LSN_CLOCK_OFF, /* lsn_stats_t.sender_clock_bad */
} hub_api_lsn_clock_t;

typedef enum {
    HUB_API_LSN_PLAYING = 0,
    HUB_API_LSN_SILENT,
    HUB_API_LSN_LEFT,
} hub_api_lsn_state_t;

/** One phone as the hub keeps it: its last REPORT (net_mcast's table, p4-mcast; multicast.md "REPORT"). */
typedef struct {
    uint32_t id;          /* show_id: the random id for this show */
    uint32_t last_ms;     /* the hub's uptime at its last report */
    uint8_t stream;       /* the hub's stream number 1..16, 0 = a stream the hub does not send */
    uint8_t path;         /* hub_api_lsn_path_t */
    uint8_t reason;       /* hub_api_lsn_reason_t, or a code this hub does not know */
    uint8_t timing;       /* hub_api_lsn_timing_t */
    uint8_t clock;        /* hub_api_lsn_clock_t */
    uint8_t frames;       /* the copy's frames per packet, 0 on the multicast */
    bool left;            /* flags bit 2: its last report was the one sent when it stopped */
    bool captions, voice; /* flags bits 0, 1 */
    bool screen_off;      /* flags bit 3 */
    uint16_t window_ms;   /* the counts' window */
    uint16_t received, lost, concealed, late; /* packets of its last window */
    int16_t behind_ms;    /* + later than P, - earlier, 0 on time or no P */
    int16_t output_ms;    /* -1 = not measured */
    uint16_t delay_ms;    /* the playout delay in use */
    int16_t clock_ppm10;  /* the hub's clock against the phone's, 0.1 ppm; HUB_API_LSN_PPM_UNKNOWN */
    uint16_t reports_lost; /* REPORTs missing by their tag since the hub first kept it (hub_api_lsn_tag_gap()) */
    char app[HUB_API_LSN_APP_MAX + 1];
} hub_api_lsn_phone_t;

/** One entry of `streams`. The figures are over its playing phones; valid only while phones > 0 (else null). */
typedef struct {
    bool shown;         /* written: sent by the hub now, or named by a kept phone */
    uint16_t phones, direct, multicast, left, silent;
    uint16_t loss_median_pml, loss_p95_pml;
    int16_t behind_median_ms, behind_p95_ms;
    uint8_t worst_n;
    uint16_t worst[HUB_API_LSN_WORST]; /* indices into the phone table, the worst first */
} hub_api_lsn_stream_t;

/** `totals`; reports, rejected and dropped are net_mcast's counters, which the caller fills in. */
typedef struct {
    uint16_t phones, direct, multicast, left, silent, known;
    uint32_t reports, rejected, dropped;
} hub_api_lsn_totals_t;

typedef struct {
    hub_api_lsn_totals_t totals;
    hub_api_lsn_stream_t stream[HUB_API_LSN_STREAMS]; /* by stream number; write the shown ones 1..16, then 0 */
} hub_api_lsn_view_t;

/** "none", "multicast", "direct" ("none" outside). */
const char *hub_api_lsn_path_name(int path);
/** "none", "full", "not_local", "unknown_stream", "off", "version", "on_request", "expired", "replaced", "no_offer",
 *  "app_off", "asking", "not_arriving", "no_answer" (np_direct_reason_name()'s); "unknown" for any other code. */
const char *hub_api_lsn_reason_name(int reason);
/** "off", "on_time", "late_wifi", "late_output", "measuring", "early"; "unknown" outside. */
const char *hub_api_lsn_timing_name(int timing);
/** "unknown", "ok", "off" ("unknown" outside). */
const char *hub_api_lsn_clock_name(int clock);
/** "playing", "silent", "left" ("?" outside). */
const char *hub_api_lsn_state_name(int state);

/** The phone's state at now_ms: left (its last report was the stop one), else silent after SILENT_MS. */
hub_api_lsn_state_t hub_api_lsn_state(const hub_api_lsn_phone_t *p, uint32_t now_ms);

/** The hub forgets the phone: its last report is older than HUB_API_LSN_KEEP_MS. */
bool hub_api_lsn_expired(const hub_api_lsn_phone_t *p, uint32_t now_ms);

/** loss_pct in per mille: 1000 * (lost + late) / (received + lost), rounded half up, at most 1000; 0 without packets. */
uint16_t hub_api_lsn_loss_pml(const hub_api_lsn_phone_t *p);

/**
 * The per-stream figures and totals of n kept phones at now_ms (expired ones are skipped). sent[s] (s 1..16) says
 * which streams the hub sends now (shown with 0 phones); NULL = none. When on is false the view is empty but for
 * the counters, which the caller sets afterwards. No allocation (nearest-rank medians by counting).
 */
void hub_api_lsn_aggregate(const hub_api_lsn_phone_t *ph, size_t n, uint32_t now_ms, bool on,
                           const bool sent[HUB_API_LSN_STREAMS], hub_api_lsn_view_t *out);

/**
 * The listing order of `phones`: the indices of at most max kept phones of `stream` (0 = every stream; else 1..16)
 * into idx, playing ones the worst first (loss per mille, then the signed behind_ms, both descending, then the
 * lower id), then
 * silent, then left (each the most recent report first), ties in table order. Returns how many were written;
 * *matching (may be NULL) = every kept phone of that choice. O(n * max), no allocation.
 */
size_t hub_api_lsn_list(const hub_api_lsn_phone_t *ph, size_t n, uint32_t now_ms, int stream, uint16_t *idx,
                        size_t max, size_t *matching);

/**
 * The query of GET /listeners: stream and n as sent (NULL = absent). OK with *stream_out 0 (all) or 1..16 and
 * *n_out (HUB_API_LSN_LIST_DEFAULT when absent); else HUB_API_ERR_BAD_ARG with *field "stream" or "n" and
 * *message HUB_API_LSN_STREAM_ARG_TEXT / HUB_API_LSN_N_ARG_TEXT (an empty value, not a whole number, outside).
 */
hub_api_err_t hub_api_lsn_query(const char *stream, const char *n, int *stream_out, unsigned *n_out, const char **field,
                                const char **message);

/** The id as 8 lowercase hex digits into out (9 bytes). Returns out. */
const char *hub_api_lsn_id_hex(uint32_t id, char out[9]);

/** A per-mille figure as `loss_pct` writes it, one decimal ("0.0", "1.2", "100.0") into out (8 bytes). Returns out. */
const char *hub_api_lsn_pct(uint16_t pml, char out[8]);

/** clock_ppm as the JSON writes it, one decimal ("-12.3", "0.0") into out (8 bytes); false (out "") for
 *  HUB_API_LSN_PPM_UNKNOWN: write null. */
bool hub_api_lsn_ppm(int16_t ppm10, char out[8]);

/**
 * REPORTs missed between two tags of one phone (1..65535, then 1 again; never 0): 0 for the first one (prev 0) and a
 * repeat (tag == prev), else the tags skipped. The keeper adds it to reports_lost.
 */
uint16_t hub_api_lsn_tag_gap(uint16_t prev, uint16_t tag);

/**
 * The operator's line (`text`): "Listeners: 37 phones (30 direct copy, 7 shared stream); 1 stopped reporting."
 * ("1 phone"; the part after ';' only while silent > 0), "Listeners: no phone has reported yet." (known 0), "Listener
 * reports: off (the phone streams do not run)." (on false). Returns buf (112 bytes hold every line).
 */
const char *hub_api_lsn_text(const hub_api_lsn_totals_t *t, bool on, char *buf, size_t len);

/* ---- The hub's answer (added 2026-10-19, p4-ctl/listeners): what hub_ctl_get_listeners() builds from p4-mcast's
 * net_mcast_get_reports() and the live profile; the transports write it as the JSON of control-api.md. ---- */

#define HUB_API_LSN_TEXT_MAX 112u /* hub_api_lsn_text()'s longest line + NUL */

/** What the phone table's keeper gives besides the phones (net_mcast_reports_t's fields, p4-mcast). */
typedef struct {
    bool on;                          /* the hub takes reports now: the phone streams run */
    uint32_t reports, rejected, dropped; /* totals' counters since boot */
    uint32_t now_ms;                  /* the uptime the copy was taken at: every age is against it */
    bool sent[HUB_API_LSN_STREAMS];   /* by stream number 1..16: sent now; [0] false */
} hub_api_lsn_source_t;

/** One phone of a stream's `worst`, copied out of the table. */
typedef struct {
    uint32_t id;
    uint16_t loss_pml;
    int16_t behind_ms;
} hub_api_lsn_worst_t;

/** status.listeners: the totals of the same moment. */
typedef struct {
    bool on;
    hub_api_lsn_totals_t totals;      /* the phone counts and the counters */
    char text[HUB_API_LSN_TEXT_MAX];
} hub_api_lsn_summary_t;

/**
 * GET /api/v1/listeners, self-contained (no index into the table: the phones and the worst are copies). About 12 KB:
 * the caller's (heap or PSRAM), never on a task's stack.
 */
typedef struct {
    bool on;
    uint32_t uptime_ms;               /* = the source's now_ms */
    int stream;                       /* the query: 0 = every stream; else only view.stream[stream] is shown */
    hub_api_lsn_view_t view;          /* totals (with the counters) and per stream; write a stream only when shown,
                                         1..16 then 0; its worst[] indices are the table's: write worst[s] below */
    hub_api_lsn_worst_t worst[HUB_API_LSN_STREAMS][HUB_API_LSN_WORST]; /* view.stream[s].worst_n of them */
    char name[HUB_API_LSN_STREAMS][SHOW_BCAST_NAME_MAX]; /* the live profile's name of an enabled stream, else "" */
    uint16_t listed, more;            /* phone[0..listed): the listing order; more = left out of the same choice */
    hub_api_lsn_phone_t phone[HUB_API_LSN_LIST_MAX];
    char text[HUB_API_LSN_TEXT_MAX];
} hub_api_lsn_answer_t;

/**
 * The totals of n kept phones at now_ms (the phone counts; the counters 0, the caller's), in one pass without the
 * per-stream figures: status.listeners at 5 Hz. Equal to hub_api_lsn_aggregate()'s totals.
 */
void hub_api_lsn_count(const hub_api_lsn_phone_t *ph, size_t n, uint32_t now_ms, bool on, hub_api_lsn_totals_t *out);

/** status.listeners from a copy of the table and its source (src NULL = off, counters 0). */
void hub_api_lsn_summary(const hub_api_lsn_phone_t *ph, size_t n, const hub_api_lsn_source_t *src,
                         hub_api_lsn_summary_t *out);

/** `streams[].name`: the profile's name of hub stream s (1..4 [broadcast.N], 5..16 [phone.1..12]) while that
 *  section is enabled; "" for 0, outside, a disabled section or p NULL. */
const char *hub_api_lsn_stream_name(const show_profile_t *p, unsigned s);

/**
 * The whole answer of GET /listeners from a copy of the table (n phones), its source (NULL = off) and the live
 * profile (NULL = no names), for the query's stream (0 or 1..16) and max (0..HUB_API_LSN_LIST_MAX; larger is
 * capped) as hub_api_lsn_query() returned them: aggregate, the counters, the shown streams, the worst, the listing,
 * the line. With on false: no streams, no phones, the counters kept.
 */
void hub_api_lsn_answer(const hub_api_lsn_phone_t *ph, size_t n, const hub_api_lsn_source_t *src,
                        const show_profile_t *profile, int stream, unsigned max, hub_api_lsn_answer_t *out);

/* ------------------------------------------------------------------------- */
/* The Auracast chain (control-api.md "The Auracast chain"): the measured      */
/* path latency, the Bluetooth channel map, the transmitters' slots, kit.ini.  */
/* Added 2026-10-24. src/hub_api_chain.c.                                      */
/* ------------------------------------------------------------------------- */

#define HUB_API_LATENCY_US_MIN 20000u   /* auracast_latency us: 0 (the estimate) or MIN..MAX */
#define HUB_API_LATENCY_US_MAX 1000000u

/** auracast_latency's rule: 0 (back to the estimate) or HUB_API_LATENCY_US_MIN..MAX. */
bool hub_api_latency_ok(uint32_t us);

/** "estimate", "measured", "reported" ("?" if out of range). */
const char *hub_api_path_source_name(hub_api_path_source_t s);

/**
 * The on-air question of an auracast_latency that moves the Auracast delay, from the latencies in use before and
 * after (the estimate's value for 0): "Applying moves the Auracast sound 5.5 ms earlier: Auracast listeners hear a
 * short jump." (a larger latency = a smaller delay = earlier). Returns buf (96 bytes hold every text).
 */
const char *hub_api_latency_confirm_text(uint32_t old_us, uint32_t new_us, char *buf, size_t len);

#define HUB_API_CHAN_MAP_LEN 5       /* LINK_CHAN_MAP_LEN: 37 Bluetooth LE data channels, bit i = channel i (hub_ctl
                                        * checks these against link_proto) */
#define HUB_API_CHAN_COUNT   37
#define HUB_API_CHAN_MIN     15      /* LINK_CHAN_MAP_MIN_USED: fewer is refused */
#define HUB_API_CHAN_GOOD    22      /* fewer is accepted but crowded */
#define HUB_API_WIFI_MAX     13      /* 2.4 GHz Wi-Fi channels 1..13 */
#define HUB_API_WIFI_ALL     0x1FFFu /* avoid_wifi bit n-1 = Wi-Fi channel n */
#define HUB_API_CHAN_MAP_HEX 11      /* hub_api_chan_map_hex(): 10 hex digits and the NUL */

/**
 * The Bluetooth data channels a 2.4 GHz Wi-Fi channel (1..13) covers by the research's standard margin: every data
 * channel whose centre is within 11 MHz of 2407 + 5 n MHz (data channel i: 2404 + 2 i MHz for i 0..10, 2428 +
 * 2 (i - 11) MHz for 11..36). *lo..*hi, both inclusive; false for n outside 1..13.
 */
bool hub_api_wifi_excluded(unsigned wifi, unsigned *lo, unsigned *hi);

/** The map that leaves out the channels of every Wi-Fi channel in avoid (bit n-1 = Wi-Fi n); returns the channels
 *  left. 0 = all 37 (ff ff ff ff 1f). */
unsigned hub_api_chan_map_from_wifi(uint16_t avoid, uint8_t map[HUB_API_CHAN_MAP_LEN]);

/** Channels 0..36 a map leaves in use (bits above 36 are not counted). */
unsigned hub_api_chan_map_count(const uint8_t map[HUB_API_CHAN_MAP_LEN]);

/** The map as 10 lowercase hex digits, byte 0 first (status.chan_map.map). Returns out. */
const char *hub_api_chan_map_hex(const uint8_t map[HUB_API_CHAN_MAP_LEN], char out[HUB_API_CHAN_MAP_HEX]);

/**
 * avoid_wifi as sent: Wi-Fi channel numbers 1..13 separated by commas, spaces allowed around them, each once, any
 * order; "" (or only spaces, or NULL) = none. HUB_API_OK with *avoid, else HUB_API_ERR_BAD_ARG with the message
 * ("avoid_wifi: Wi-Fi channels 1..13, separated by commas", "avoid_wifi: Wi-Fi 6 twice").
 */
hub_api_err_t hub_api_wifi_parse(const char *s, uint16_t *avoid, char *msg, size_t len);

/** avoid as kit.ini and the journal write it: "1,6", "" for none. Returns buf (40 bytes hold every list). */
const char *hub_api_wifi_list_text(uint16_t avoid, char *buf, size_t len);

/* status.chan_map's applied (hub_api_chan_map_applied()). */
typedef enum {
    HUB_API_CHAN_APPLIED_UNKNOWN = 0, /* no transmitter reports a map (no link, or older S31 firmware) */
    HUB_API_CHAN_APPLIED_WAITING,     /* at least one uses another map or holds this one for its next start */
    HUB_API_CHAN_APPLIED_ALL,         /* every transmitter that reports a map uses this one */
} hub_api_chan_applied_t;

/** "unknown", "waiting", "all" ("?" if out of range). */
const char *hub_api_chan_applied_name(hub_api_chan_applied_t a);

/* One transmitter's map as its last STATUS reports it (link_status_t's chan_map, chan_map_flags). */
typedef struct {
    bool have_status;                  /* a STATUS came (hub_s31_info_t.have_status) */
    uint8_t map[HUB_API_CHAN_MAP_LEN]; /* the map in use; all zero = not reported (older firmware) */
    bool pending;                      /* chan_map_flags LINK_CHAN_MAP_PENDING: a map waits for the next start */
} hub_api_tx_map_t;

/**
 * applied from the transmitters' maps: WAITING as soon as one reports another map or a pending one; else UNKNOWN
 * when one with a STATUS does not report a map, or none has a STATUS; else ALL.
 */
hub_api_chan_applied_t hub_api_chan_map_applied(const uint8_t venue[HUB_API_CHAN_MAP_LEN], const hub_api_tx_map_t *tx,
                                                unsigned n);

/* The setting: status.chan_map (hub_ctl_get_chan_map_setting()). */
typedef struct {
    uint16_t avoid_wifi;               /* bit n-1 = Wi-Fi channel n avoided; 0 = none */
    uint8_t map[HUB_API_CHAN_MAP_LEN]; /* the map that follows from it */
    uint8_t channels;                  /* data channels the map leaves in use, HUB_API_CHAN_MIN..37 */
    bool crowded;                      /* channels < HUB_API_CHAN_GOOD */
    bool stored;                       /* kit.ini holds this setting */
    hub_api_chan_applied_t applied;
} hub_api_chan_map_t;

/**
 * The chan_map action's check: avoid_wifi (hub_api_wifi_parse()) and at least HUB_API_CHAN_MIN channels left
 * ("Avoiding Wi-Fi 1, 6 and 11 leaves 5 Bluetooth channels; at least 15 are needed."). HUB_API_OK fills out's avoid_wifi, map, channels and crowded (stored false, applied
 * UNKNOWN: the caller's); else HUB_API_ERR_BAD_ARG with the message (field avoid_wifi) and out untouched.
 */
hub_api_err_t hub_api_chan_map_set(const char *avoid_wifi, hub_api_chan_map_t *out, char *msg, size_t len);

/** hub_api_chan_map_set() for a list already parsed (kit.ini, bit n-1 = Wi-Fi n): the same check. */
hub_api_err_t hub_api_chan_map_set_mask(uint16_t avoid, hub_api_chan_map_t *out, char *msg, size_t len);

/** The operator's line (status.chan_map.text). Returns buf (200 bytes hold every line). */
const char *hub_api_chan_map_text(const hub_api_chan_map_t *m, char *buf, size_t len);

/* The transmitters' slots (transmitters[].status.health[], from link_slot_health_t). hub_api does not include
 * link_proto.h (the touchscreen preview and web_host build hub_api without it); these are its values, and hub_ctl
 * checks that they match. */
#define HUB_API_HEALTH_SILENT       0x01u  /* LINK_HEALTH_SILENT */
#define HUB_API_HEALTH_DIGITAL_ZERO 0x02u  /* LINK_HEALTH_DIGITAL_ZERO */
#define HUB_API_HEALTH_CLIPPED      0x04u  /* LINK_HEALTH_CLIPPED */
#define HUB_API_HEALTH_NOT_FED      0x08u  /* LINK_HEALTH_NOT_FED */
#define HUB_API_INPUT_LOCKED        2u     /* LINK_IN_LOCKED (0 no clock, 1 locking) */
#define HUB_API_DBFS_X10_FLOOR      (-1200) /* LINK_DBFS_X10_FLOOR: digital silence */
typedef enum {
    HUB_API_TX_OK = 0,
    HUB_API_TX_CLIPPING, /* a full-scale sample in the window */
    HUB_API_TX_SILENT,   /* RMS under -60 dBFS for the whole window, or only zeros */
    HUB_API_TX_NO_INPUT, /* the input that feeds the slot is not locked */
    HUB_API_TX_NOT_FED,  /* no encoder: the slot sends silence frames */
} hub_api_tx_state_t;

/** The slot's one word from its health flags and input_state, the first that applies: not_fed, no_input, silent,
 *  clipping, ok. */
hub_api_tx_state_t hub_api_tx_health_state(uint8_t flags, uint8_t input_state);

/** "ok", "clipping", "silent", "no_input", "not_fed" ("?" if out of range). */
const char *hub_api_tx_health_state_name(hub_api_tx_state_t s);

/** "no_clock", "locking", "locked" (link_input_state_t; "?" otherwise), as status.transmitters[].status.input. */
const char *hub_api_tx_input_name(uint8_t input_state);

/** A level in 0.1 dBFS as dBFS, at most 0 and at least -120 (HUB_API_DBFS_X10_FLOOR = digital silence). */
float hub_api_dbfs_x10(int16_t x10);

/** The enabled broadcast (profile index 0..SHOW_MAX_BROADCASTS-1) on board ('A'/'B') and slot, -1 if none. */
int hub_api_broadcast_at(const show_profile_t *p, char board, unsigned slot);

/* kit.ini: the kit settings the hub writes (control-api.md "The settings the hub writes: kit.ini"). */
#define HUB_API_KIT_MAX_BYTES 1024

typedef struct {
    bool has_latency;    /* [auracast] path_latency_us set and valid (an empty value: not set) */
    uint32_t latency_us; /* HUB_API_LATENCY_US_MIN..MAX */
    bool has_avoid;      /* [radio] avoid_wifi set and valid (an empty value counts: none avoided) */
    uint16_t avoid_wifi; /* leaves at least HUB_API_CHAN_MIN channels */
} hub_api_kit_t;

/**
 * Parse kit.ini's text (len bytes, NUL not needed) by the file's rules (control.ini's: lowercase sections and keys,
 * comments, a BOM, CRLF). A value that breaks its rule, or a key set twice, leaves that setting unset; the other
 * still counts. Returns true when nothing was refused; false with *bad_line (1-based, 0 = the whole file) and the
 * rule in msg for the first one ("path_latency_us: 0 or 20000..1000000", "avoid_wifi: ...", "avoid_wifi: set
 * twice", "larger than 1024 bytes": then nothing is read). out is always filled.
 */
bool hub_api_kit_parse(const char *text, size_t len, hub_api_kit_t *out, int *bad_line, char *msg, size_t msg_len);

/**
 * The whole file for k (both keys; an unset one written empty), with the header comment. Returns the length, or 0
 * when cap is too small (HUB_API_KIT_MAX_BYTES always holds it).
 */
size_t hub_api_kit_format(const hub_api_kit_t *k, char *buf, size_t cap);

/* ------------------------------------------------------------------------- */
/* The hub's address and restart (control-api.md "The hub's address and      */
/* restart"). Added 2026-10-26 (hub_api_net.c).                               */
/* ------------------------------------------------------------------------- */

/*
 * Addresses are uint32_t in network byte order, as esp_ip4_addr_t.addr and sdstore's hub_storage_venue_t.hub_ip: the
 * first byte in memory is the first number of the dotted quad. The range rule (not 0.x, 127.x, 169.254.x, 224.0.0.0
 * and above, nor the subnet's network or broadcast address) is sdstore's hub_storage_hub_addr_check(), the one the
 * writer and the reader use; hub_api has the syntax, the names and the texts. hub_api does not depend on hub_storage:
 * the key numbers are hub_storage_hub_key_t's (0 address .. 4 dhcp_wait) and dhcp is HUB_STORAGE_HUB_DHCP_OFF / _FIRST;
 * hub_ctl.c checks at build time that they match.
 */
#define HUB_API_HUB_KEYS              5   /* address, netmask, gateway, dhcp, dhcp_wait (hub_storage_hub_key_t order) */
#define HUB_API_HUB_KEY_CLEAR         5   /* the action's `clear` field (hub_api_hub_addr_field(), _rule_text() only) */
#define HUB_API_HUB_DHCP_OFF          0   /* hub_dhcp = off: the address at once, no DHCP */
#define HUB_API_HUB_DHCP_FIRST        1   /* hub_dhcp = first: DHCP first, the address after the wait */
#define HUB_API_HUB_DHCP_WAIT_DEFAULT 8   /* seconds, when dhcp_wait is empty or absent */
#define HUB_API_HUB_DHCP_WAIT_MIN     2
#define HUB_API_HUB_DHCP_WAIT_MAX     120

/**
 * A dotted quad: four plain decimal numbers 0..255 without leading zeros, sign or spaces, joined by dots (the syntax
 * of sdstore's hub_storage_ipv4_parse(); no range rule: 0.0.0.0 parses). s NUL-terminated (NULL: false); *out in
 * network byte order; out may be NULL.
 */
bool hub_api_ipv4_parse(const char *s, uint32_t *out);

/** "192.168.50.10" for an address in network byte order (16 bytes hold every one). Returns buf. */
const char *hub_api_ipv4_text(uint32_t addr, char *buf, size_t len);

/** What hub_address asks (and what hub_storage_hub_addr_t carries, field by field). */
typedef struct {
    uint32_t ip;         /* network byte order; 0 = clear: the build's way from the next start */
    uint32_t netmask;    /* network byte order */
    uint32_t gw;         /* network byte order; 0 = no gateway */
    uint8_t dhcp;        /* HUB_API_HUB_DHCP_OFF or _FIRST */
    uint8_t dhcp_wait_s; /* with _FIRST: the seconds as sent (the range is checked here: 2..120); 0 with _OFF */
} hub_api_hub_addr_t;

/**
 * hub_address's fields (rq->address .. rq->clear as sent; NULL = absent) to values, checked in the order clear,
 * address, netmask, gateway, dhcp, dhcp_wait:
 *  - clear: "1" = a clear (*out all zero, the other fields not read); "0", "" or absent = set; else refused;
 *  - address: required, a dotted quad (hub_api_ipv4_parse());
 *  - netmask: a dotted quad, "" or absent = 255.255.255.0; gateway: a dotted quad, "" or absent = 0.0.0.0 (none);
 *  - dhcp: "off" or "first", "" or absent = off;
 *  - dhcp_wait, read only with first: plain digits without a leading zero, 2..120; "" or absent = 8.
 * Syntax and the dhcp_wait range only: the address's range rule is hub_storage_hub_addr_check()'s (the caller's).
 * @param bad on BAD_ARG the refused field's number (0..4 the keys' order, HUB_API_HUB_KEY_CLEAR); may be NULL
 * @return HUB_API_OK, or HUB_API_ERR_BAD_ARG (the answer: field hub_api_hub_addr_field(*bad), message
 *         hub_api_hub_addr_rule_text(*bad)); out is zeroed on BAD_ARG
 */
hub_api_err_t hub_api_hub_addr_parse(const hub_api_req_t *rq, hub_api_hub_addr_t *out, int *bad);

/** The key 0..4 in control.ini and in info.venue (and its source / line objects): "hub_address", "hub_netmask",
 *  "hub_gateway", "hub_dhcp", "hub_dhcp_wait"; "?" for any other number. */
const char *hub_api_hub_addr_key(int key);

/** hub_address's field of key 0..5: "address", "netmask", "gateway", "dhcp", "dhcp_wait", "clear"; "?" otherwise. */
const char *hub_api_hub_addr_field(int key);

/** BAD_ARG's message for key 0..5 (under 128 bytes, hub_ctl_result_t.message), e.g. "netmask: a contiguous mask
 *  from 255.0.0.0 to 255.255.255.252"; "?" otherwise. */
const char *hub_api_hub_addr_rule_text(int key);

/** info.venue.hub_dhcp: "off" (0), "first" (1); "" for any other value. */
const char *hub_api_hub_dhcp_name(int dhcp);

/** How the hub takes its address at a start (status.network.mode, next_start.mode, hub_address's mode). */
typedef enum {
    HUB_API_NET_OFF = 0,    /* a build without a network */
    HUB_API_NET_BUILD,      /* this firmware's fixed address (CONFIG_HUB_MCAST_STATIC_IP) */
    HUB_API_NET_DHCP,       /* this firmware asks a DHCP server (CONFIG_HUB_MCAST_USE_DHCP) */
    HUB_API_NET_FIXED,      /* the setting, hub_dhcp = off */
    HUB_API_NET_DHCP_FIRST, /* the setting, hub_dhcp = first */
} hub_api_net_mode_t;

/** "off", "build", "dhcp", "fixed", "dhcp_first" ("?" outside). */
const char *hub_api_net_mode_name(hub_api_net_mode_t m);

/** Where the interface's address came from (status.network.from). */
typedef enum {
    HUB_API_NET_FROM_NONE = 0, /* no address */
    HUB_API_NET_FROM_DHCP,     /* a DHCP lease */
    HUB_API_NET_FROM_SETTING,  /* the fixed address of control.ini */
    HUB_API_NET_FROM_BUILD,    /* this firmware's fixed address */
} hub_api_net_from_t;

/** "none", "dhcp", "setting", "build" ("?" outside). */
const char *hub_api_net_from_name(hub_api_net_from_t f);

/** The build's way. */
typedef struct {
    bool network;             /* the build has the Ethernet (the phone streams' network) */
    bool dhcp;                /* it asks a DHCP server */
    uint32_t ip, netmask, gw; /* without dhcp: its fixed address, network byte order */
} hub_api_net_build_t;

/** How the hub takes its address at one start. */
typedef struct {
    uint8_t mode;             /* hub_api_net_mode_t */
    uint32_t ip, netmask, gw; /* the address it takes: FIXED's, DHCP_FIRST's after the wait, BUILD's; 0 for DHCP, OFF */
    uint8_t dhcp_wait_s;      /* DHCP_FIRST: 2..120; else 0 */
} hub_api_net_plan_t;

/**
 * The way of a start from the setting (ip 0, or setting NULL = none) and the build: OFF without a network; the
 * setting's FIXED / DHCP_FIRST (dhcp_wait_s 0 counts as HUB_API_HUB_DHCP_WAIT_DEFAULT); else BUILD with its address,
 * or DHCP.
 */
void hub_api_net_plan(const hub_api_hub_addr_t *setting, const hub_api_net_build_t *build, hub_api_net_plan_t *out);

/**
 * Where the interface's address ip came from: NONE for ip 0; DHCP while the DHCP client runs (a lease); SETTING when
 * the way is FIXED or DHCP_FIRST and ip is the setting's; else BUILD (a fixed address the setting did not give).
 */
hub_api_net_from_t hub_api_net_from(const hub_api_net_plan_t *now, uint32_t ip, bool dhcp_client_running);

/** status.network. */
typedef struct {
    hub_api_net_plan_t now;   /* this boot's way: mode, dhcp_wait (and the address it asks) */
    bool link_up;             /* the Ethernet is connected and up */
    uint32_t ip, netmask, gw; /* the interface's now, network byte order; ip 0 = none (then all 0) */
    uint8_t from;             /* hub_api_net_from_t */
    uint32_t since_ms;        /* when the interface took ip, ms since boot; 0 = none */
    bool has_next;            /* a hub_address action saved a setting this boot: next_start is not null */
    hub_api_net_plan_t next;  /* ... the way of the next start */
} hub_api_net_t;

/**
 * status.network.text, e.g. "Address 192.168.50.20, the fixed address from the settings.", "Address 192.168.1.34
 * from the DHCP server.", "No address yet: waiting for a DHCP server.", "No network: the Ethernet cable is not
 * connected.", "This firmware has no network."; with has_next " From the next start: 192.168.50.30 (fixed). Restart
 * the hub to use it." (224 bytes hold every one). Returns buf.
 */
const char *hub_api_net_text(const hub_api_net_t *n, char *buf, size_t len);

/**
 * hub_address's answer text for the next start's way p: "Saved: from its next start the hub uses 192.168.50.20 (no
 * DHCP). Restart the hub to use it.", "Saved: from its next start the hub asks a DHCP server first and uses
 * 192.168.50.20 if none answers within 8 s. Restart the hub to use it.", after a clear "Cleared: from its next start
 * the hub takes this firmware's fixed address 192.168.50.10. Restart the hub to use it." / "Cleared: from its next
 * start the hub asks a DHCP server for its address. Restart the hub to use it." (224 bytes). Returns buf.
 */
const char *hub_api_hub_addr_saved_text(const hub_api_net_plan_t *p, char *buf, size_t len);

/**
 * The two "between films" rules of hub_api_show_names_check() alone: the Show Player's report (np at now_ms; NULL =
 * none held: a film plays while it is playing, paused, blackout, or armed under HUB_API_SHOW_ARMED_MIN_MS), then the
 * USB input silent for HUB_API_SHOW_QUIET_MS. HUB_API_SHOW_NAMES_OK, _FILM or _SOUND. hub_address and restart are
 * refused (FILM_PLAYING, `rule` hub_api_show_names_rule()) unless OK.
 */
hub_api_show_names_t hub_api_film_check(const hub_api_np_t *np, uint64_t now_ms, uint64_t quiet_ms);

/** FILM_PLAYING's message of hub_address or restart (cmd) for rule r (_FILM or _SOUND); "" otherwise (under 128). */
const char *hub_api_film_text(hub_api_cmd_t cmd, hub_api_show_names_t r);

#define HUB_API_RESTART_DELAY_MS     1000u /* restart: the hub restarts this long after its answer */
#define HUB_API_RESTART_CONFIRM_TEXT "Restart the hub? Every broadcast and phone stream stops until the hub is back."

/** restart's answer text: "The hub restarts in 1 s." (ms rounded up to whole seconds, at least 1). Returns buf. */
const char *hub_api_restart_text(uint32_t ms, char *buf, size_t len);

/* ------------------------------------------------------------------------- */
/* The answer cache (control-api.md "How fresh the answers are"). Added 2026-10-26 */
/* ------------------------------------------------------------------------- */

/* The bench (show-ready step 4 part A, 2026-10-26): about 25 answers a second during a 16-stream film took core 1's
 * web server and TCP/IP task to about 38 % and slowed the audio task on core 0. A read answer that the apps poll is
 * built at most once per its age; the polls in between copy the bytes of the last one. An answer is built again at
 * once when hub_ctl's generation changed (every change made through hub_ctl: an action, a confirmation, the state,
 * a push's progress), so what an action changed shows in the very next answer; what the hub's modules count (meters,
 * packets, uptime_ms) shows within the age. The builder runs without the cache's lock: two tasks may build at the
 * same moment, never wait for each other's build, and the newer answer stays. */

typedef enum {
    HUB_API_CACHE_STATUS = 0, /* GET /api/v1/status (the event stream's status too) */
    HUB_API_CACHE_INFO,       /* GET /api/v1/info */
    HUB_API_CACHES,
} hub_api_cache_id_t;

#define HUB_API_CACHE_STATUS_MS   250u  /* status: built at most 4 times a second */
#define HUB_API_CACHE_INFO_MS     1000u /* info: what the hub is (it changes with a card or a profile: generation) */
#define HUB_API_CACHE_PROFILES_MS 2000u /* the library listing of GET /profiles (card I/O); saves and deletes go
                                           through hub_ctl: generation */
#define HUB_API_CACHE_LSN_MS      500u  /* the copy of the phones' reports (status.listeners, GET /listeners) */

/** The answer's age limit in ms (HUB_API_CACHE_STATUS_MS, HUB_API_CACHE_INFO_MS); 0 for an unknown id (no cache). */
uint32_t hub_api_cache_max_age_ms(hub_api_cache_id_t id);

/**
 * Whether something taken at built_ms with generation built_gen still serves at now_ms with generation gen: the
 * same generation and now_ms - built_ms < max_age_ms (uint32 ms that wrap). A built_ms after now_ms (a task that
 * read the clock later kept its answer first) is not fresh: the caller builds. max_age_ms 0: never fresh.
 */
bool hub_api_cache_fresh(uint32_t built_ms, uint32_t built_gen, uint32_t now_ms, uint32_t gen, uint32_t max_age_ms);

/** The cache's lock: the caller's (a mutex on the hub); NULL functions = none (one task, the host tests). */
typedef struct {
    void (*lock)(void *arg);
    void (*unlock)(void *arg);
    void *arg;
} hub_api_cache_lock_t;

/**
 * Builds an answer into out (cap bytes): returns its length (out[len] = '\0'), *status the answer's status (200 =
 * the one to keep; any other is passed on and not kept). Called without the cache's lock held.
 */
typedef size_t (*hub_api_cache_build_fn)(void *ctx, char *out, size_t cap, int *status);

typedef struct {
    char *buf;              /* the caller's buffer (PSRAM on the hub), cap bytes */
    size_t cap;
    size_t len;             /* the kept answer, buf[len] = '\0' */
    int status;
    uint32_t built_ms;      /* the moment before its build */
    uint32_t gen;           /* the generation before its build */
    bool valid;
    uint32_t hits, builds;  /* answers copied / built (kept or not) */
    uint32_t not_kept;      /* builds not kept: not 200, too long for buf, or older than the kept one */
    hub_api_cache_lock_t lk;
} hub_api_cache_t;

/** An empty cache over buf (cap bytes; buf NULL or cap 0: every answer is built, nothing kept). lk may be NULL. */
void hub_api_cache_init(hub_api_cache_t *c, char *buf, size_t cap, const hub_api_cache_lock_t *lk);

/**
 * The answer into out (cap bytes): a copy of the kept one when hub_api_cache_fresh(kept, now_ms, gen, max_age_ms)
 * and it fits out (*hit true, no build); else build(ctx, out, cap, status) without the lock, and the answer kept
 * when its status is 200, it fits buf and nothing newer was kept meanwhile. now_ms and gen are read by the caller
 * BEFORE the call (so a change during a build shows in the next answer). Returns the length (as build returns it).
 * hit may be NULL. The kept bytes are exactly what build wrote: a copy equals a build of the same moment.
 */
size_t hub_api_cache_answer(hub_api_cache_t *c, uint32_t now_ms, uint32_t gen, uint32_t max_age_ms,
                            hub_api_cache_build_fn build, void *ctx, char *out, size_t cap, int *status, bool *hit);

/** Forget the kept answer (the next one is built). */
void hub_api_cache_drop(hub_api_cache_t *c);

/* ------------------------------------------------------------------------- */
/* Stereo, the hub's id and the line out (control-api.md "Stereo, the hub's id and the line out", ADR-0036). Added    */
/* 2026-10-28                                                                */
/* ------------------------------------------------------------------------- */

/* Read only. Without the stereo code every version goes out in mono (capacity 0, channels 1, air_stereo false); no
 * firmware drives a line out (absent). Since 2026-11-02 hub_ctl_get_stereo() fills the phone streams' capacity and
 * channels (ADR-0036 S2); air_stereo and broadcasts stay false and 0 until S3, the line out until p4-audio's DAC
 * contract; their meaning does not change. */

/** info.stereo: what this firmware can send in stereo at once. */
typedef struct {
    uint8_t phone_streams; /* stereo phone streams (the hub's encoders and the encoder card's together); 0 = none */
    uint8_t broadcasts;    /* stereo Auracast broadcasts over all boards, each with its mono copy; 0 = none */
} hub_api_stereo_cap_t;

/**
 * info.stereo.text: "This firmware sends every version in mono.", "Stereo: up to 4 phone streams; Auracast in
 * mono.", "Stereo: up to 4 phone streams and 1 Auracast broadcast (with its mono copy).", "Stereo: up to 2 Auracast
 * broadcasts (each with its mono copy); phone streams in mono." (96 bytes hold every one). Returns buf.
 */
const char *hub_api_stereo_text(const hub_api_stereo_cap_t *c, char *buf, size_t len);

/** What the hub can and does send in stereo now: info.stereo, status.multicast.*.channels, broadcasts[].air_stereo. */
typedef struct {
    hub_api_stereo_cap_t cap;
    uint8_t channels[HUB_API_STREAMS_ALL]; /* per hub stream 1..16 (index stream - 1): 1 or 2; 1 for one not sent */
    bool air_stereo[SHOW_MAX_BROADCASTS];  /* per broadcast (profile order): on air as a stereo BIG (FL + FR) */
    /* Added 2026-11-03: why a stream announced stereo is sent mono now (hub_api_mono_reason_t), per hub stream */
    uint8_t mono_reason[HUB_API_STREAMS_ALL];
} hub_api_stereo_t;

/** Every version mono: capacity 0 and 0, every stream 1 channel, no broadcast stereo. */
void hub_api_stereo_mono(hub_api_stereo_t *out);

/**
 * A version's usb_channel_r: its right channel when stereo is set and it is a valid pair (mix with mix_with =
 * usb_channel + 1, usb_channel even: USB 1+2 .. 15+16), else -1 (a mono version, or a pair the rule does not take:
 * it plays the mono mix).
 */
int hub_api_version_right(bool stereo, int usb_channel, bool mix, int mix_with);

/** info.hub_id: "inclusia-" and 12 lowercase hex digits; this many bytes with the NUL (clients take up to 32). */
#define HUB_API_HUB_ID_MAX 22

/** info.hub_id from the hub P4's Ethernet MAC: "inclusia-a1b2c3d4e5f6" for A1:B2:C3:D4:E5:F6. Returns buf. */
const char *hub_api_hub_id_text(const uint8_t mac[6], char *buf, size_t len);

typedef enum {
    HUB_API_LINE_KIND_NONE = 0, /* "none": no line out */
    HUB_API_LINE_KIND_STEREO,   /* "line_stereo": two outputs, left and right (the PCM5122 HAT) */
    HUB_API_LINE_KINDS,
} hub_api_line_kind_t;

typedef enum {
    HUB_API_LINE_ABSENT = 0, /* "absent": no line out */
    HUB_API_LINE_OFF,        /* "off": present, carries nothing */
    HUB_API_LINE_ON,         /* "on": plays its source */
    HUB_API_LINE_ERROR,      /* "error": the board stopped answering */
    HUB_API_LINE_STATES,
} hub_api_line_state_t;

typedef enum {
    HUB_API_LINE_SRC_NONE = 0, /* "none" */
    HUB_API_LINE_SRC_STREAM,   /* "stream": a version as its hub stream carries it */
    HUB_API_LINE_SRC_USB,      /* "usb": USB channels as they come */
    HUB_API_LINE_SOURCES,
} hub_api_line_source_t;

/** The names of the three (control-api.md); "?" outside. */
const char *hub_api_line_kind_name(hub_api_line_kind_t k);
const char *hub_api_line_state_name(hub_api_line_state_t s);
const char *hub_api_line_source_name(hub_api_line_source_t s);

#define HUB_API_LINE_CHIP_MAX     16  /* info.line_out.chip with the NUL */
#define HUB_API_LINE_LEVEL_MIN_DB (-60)

/** info.line_out: what the hub has (fixed for a boot). */
typedef struct {
    bool present;                     /* this firmware drives a line out and found its board */
    uint8_t kind;                     /* hub_api_line_kind_t */
    uint8_t outputs;                  /* 0, or 2 for HUB_API_LINE_KIND_STEREO */
    char chip[HUB_API_LINE_CHIP_MAX]; /* "PCM5122"; "" without one */
    bool level;                       /* the hub sets its level and mute */
} hub_api_line_out_info_t;

/** status.line_out: what it does now. */
typedef struct {
    uint8_t state;                 /* hub_api_line_state_t */
    uint8_t source;                /* hub_api_line_source_t */
    uint8_t stream;                /* with SRC_STREAM: the hub stream 1..16; 0 otherwise */
    char name[SHOW_BCAST_NAME_MAX]; /* with SRC_STREAM: the stream's name; "" otherwise */
    int8_t usb_channel;            /* left, or the one channel; -1 = none */
    int8_t usb_channel_r;          /* right; -1 = none (one channel, or none) */
    bool mono;                     /* both outputs carry the same signal */
    int8_t level_db;               /* HUB_API_LINE_LEVEL_MIN_DB..0; 0 without a level control */
    bool muted;
} hub_api_line_out_t;

/** Today's values (and every hub without a line out): not present, absent, the defaults of control-api.md. */
void hub_api_line_out_none(hub_api_line_out_info_t *info, hub_api_line_out_t *now);

/** info.line_out.text: "No line out.", "Line out, stereo (PCM5122)." (64 bytes). Returns buf. */
const char *hub_api_line_out_info_text(const hub_api_line_out_info_t *info, char *buf, size_t len);

/**
 * status.line_out.text: "No line out.", "Line out: off.", "Line out: Cinema EL in stereo, -6 dB.", "Line out: Cinema
 * EL (mono), muted.", "Line out: USB 3+4 in stereo.", "Line out: USB 3 (mono).", "Line out: the board does not
 * answer." The level shows only with info's level control and below 0 dB; "muted" replaces it. 128 bytes. Returns buf.
 */
const char *hub_api_line_out_text(const hub_api_line_out_info_t *info, const hub_api_line_out_t *now, char *buf,
                                  size_t len);

/** What the DAC's driver reports (audio_hub_line_out_t, plain, so that this stays host-tested). Added 2026-11-03. */
typedef struct {
    bool present;       /* the DAC answered at boot */
    const char *chip;   /* "PCM5122", or NULL / "" */
    uint8_t outputs;    /* 2 when present */
    uint8_t state;      /* hub_api_line_state_t's numbers */
    uint8_t stream;     /* the hub stream 1..16 it plays, else 0 */
    bool stereo;        /* the last block played the stream's own left/right pair */
    int8_t level_db;
    bool muted;
    /* added 2026-11-04 (the hall's own pair; audio_hub_line_out_t's fields of the same names): what it plays */
    uint8_t source; /* HUB_API_LINE_SET_STREAM (0, zero-filled: as before), _USB or _OFF */
    int8_t usb_l;   /* with _USB: the left USB channel, 0-based; -1 otherwise */
    int8_t usb_r;   /* with _USB: the right one; -1 = usb_l on both sides */
    bool mono;      /* with _USB: both outputs the same (one channel, or a pair's mix) */
} hub_api_line_in_t;

/**
 * info.line_out and status.line_out (either may be NULL) from the DAC's report, the live profile and the live routes
 * (SHOW_MAX_BROADCASTS entries, NULL = the profile's): not present = hub_api_line_out_none(); off and error = the
 * defaults; on = the stream's name and USB channels, `mono` unless the last block played its pair. A stream the profile
 * does not have reads "stream N" in the line (name ""), channel -1. Added 2026-11-03. Since 2026-11-04 a source
 * HUB_API_LINE_SET_USB reads `usb` with in's usb_l, usb_r and mono (stream 0, name "").
 */
void hub_api_line_out_of(const hub_api_line_in_t *in, const show_profile_t *p, const hub_api_route_t *routes,
                         hub_api_line_out_info_t *info, hub_api_line_out_t *now);

/* ---- The hall's own pair: the profile's [line_out] (control-api.md "The hall's line out", added 2026-11-04). ----
 * What hub_ctl hands to audio_hub_set_line_out(): audio_hub_line_set_t's fields and numbers (hub_ctl copies them
 * field by field and _Static_asserts the numbers), plain so that this stays host-tested. Without SHOW_HAS_LINE_OUT
 * (a show_profile without the section) every profile plays the default: stream 1 at the build's level. */
#define HUB_API_LINE_SET_STREAM    0 /* = AUDIO_HUB_LINE_SRC_STREAM = SHOW_LINE_SRC_STREAM */
#define HUB_API_LINE_SET_USB       1 /* = AUDIO_HUB_LINE_SRC_USB = SHOW_LINE_SRC_USB */
#define HUB_API_LINE_SET_OFF       2 /* = AUDIO_HUB_LINE_SRC_OFF = SHOW_LINE_SRC_OFF */
#define HUB_API_LINE_KEEP          1 /* = AUDIO_HUB_LINE_KEEP: level_db / muted stay as they are */
#define HUB_API_LINE_LEVEL_DEFAULT 2 /* = AUDIO_HUB_LINE_LEVEL_DEFAULT: the build's level */

typedef struct {
    uint8_t source;  /* HUB_API_LINE_SET_* */
    uint8_t stream;  /* with STREAM: 1..16; 0 otherwise */
    int8_t usb_l;    /* with USB: 0-based; -1 otherwise */
    int8_t usb_r;    /* with USB: 0-based, -1 = usb_l on both sides; -1 otherwise */
    bool mono;       /* with USB and usb_r: (L + R) / 2 on both sides */
    int8_t level_db; /* -60..0, or HUB_API_LINE_LEVEL_DEFAULT (level_db not set) */
    int8_t muted;    /* always HUB_API_LINE_KEEP: the profile has no mute */
} hub_api_line_set_t;

/** The profile's [line_out] as audio_hub_set_line_out() takes it: the fields a source does not use read 0 / -1 /
 *  false; stream 0 (zero-filled) = 1; level_db not set = HUB_API_LINE_LEVEL_DEFAULT; muted HUB_API_LINE_KEEP. */
void hub_api_line_set_of(const show_profile_t *p, hub_api_line_set_t *out);

/** Two profiles whose line out plays the same (hub_api_line_set_of() equal): false = an `audio` change. */
bool hub_api_line_out_same(const show_profile_t *a, const show_profile_t *b);

/**
 * The card check of the line out (after show_profile_for_card()): with source usb, both channels on a card of
 * in_channels channels. False with "line_out: USB 9 is not on this Inclusia's 8-channel card" in err (the 1-based
 * channel; the firmware would play silence there). True for a stream or off.
 */
bool hub_api_line_out_card_ok(const show_profile_t *p, uint8_t in_channels, char *err, size_t len);

/** True if old and neu differ in [line_out] and in nothing else that is heard (hub_api_profile_impact() of neu
 *  with old's line out is 0 but `live`): the question is then HUB_API_LINE_CONFIRM_TEXT. */
bool hub_api_profile_line_out_only(const show_profile_t *old, const show_profile_t *neu, uint8_t in_channels);

/* The on-air question of a profile change heard only on the line out (an `audio` change of [line_out] alone). */
#define HUB_API_LINE_CONFIRM_TEXT \
    "Applying changes what the hall's speakers play (the line out); the broadcasts and phones are not touched."

/* Why a stream announced stereo is sent mono (status.multicast's `mono_reason`; the numbers of net_mcast's
 * net_mcast_mono_reason_t, _Static_assert-ed in hub_ctl). Added 2026-11-03. */
typedef enum {
    HUB_API_MONO_NONE = 0,        /* no such reason: the field is absent */
    HUB_API_MONO_HUB_ENCODER,     /* "hub_encoder": the hub's own encoders send it (always mono) */
    HUB_API_MONO_LAPTOP,          /* "laptop_mono": the laptop sends it and said codec 1 */
    HUB_API_MONO_CARD_NO_STEREO,  /* "card_no_stereo": the card sends it, stereo_max 0 and no room */
    HUB_API_MONO_CARD_FULL,       /* "card_full": the card sends it, over its room for the plan's streams */
    HUB_API_MONO_NO_LINK_CHANNEL, /* "no_link_channel": no free link channel for its right side (older encoder) */
    HUB_API_MONO_NO_PAIR,         /* "no_pair": the card is asked for stereo, its feed has no pair in the block */
    HUB_API_MONO_REASONS,
} hub_api_mono_reason_t;

/** The reason's name; "" for HUB_API_MONO_NONE and outside (write no field then). */
const char *hub_api_mono_reason_name(int reason);

/* ------------------------------------------------------------------------- */
/* Each version's role and the film's original language (control-api.md "Each version's role and the film's     */
/* original language"). Added 2026-10-29 (contract/p4-ctl-captions-ad)                                          */
/* ------------------------------------------------------------------------- */

/* What a version is (media's tracks_rules.json audio_roles, the Show Player's vocabulary): the names are the
 * contract's, the numbers net_proto's np_role_t (0 unknown, then audio_roles' order; a=x-role, multicast.md "The
 * version's role"). Read only; with a profile that does not say, every version is HUB_API_ROLE_UNKNOWN and the film's
 * original language "" (unknown). */
typedef enum {
    HUB_API_ROLE_UNKNOWN = 0,  /* "unknown": not said (also an absent field) */
    HUB_API_ROLE_ORIGINAL,     /* "original": the film's own sound */
    HUB_API_ROLE_DUB,          /* "dub": dubbed into another language */
    HUB_API_ROLE_AD,           /* "ad": audio description (the mix with the describer) */
    HUB_API_ROLE_HOH,          /* "hoh": for the hard of hearing (clear dialogue) */
    HUB_API_ROLE_KIDS,         /* "kids" */
    HUB_API_ROLE_EASY,         /* "easy": easy to understand */
    HUB_API_ROLE_COMMENTARY,   /* "commentary" */
    HUB_API_ROLE_SPOKEN,       /* "spoken": spoken subtitles over the film mix (ADR-0026 point 3) */
    HUB_API_ROLES,
} hub_api_role_t;

/** The role's name ("?" outside). */
const char *hub_api_role_name(int role);

/** A role's name to the role: NULL or "" = HUB_API_ROLE_UNKNOWN; another text (case matters) = -1. */
int hub_api_role_parse(const char *s);

/** The message of a role the hub does not know (a writer's BAD_ARG / a profile's line). */
#define HUB_API_ROLE_RULE "original, dub, ad, hoh, kids, easy, commentary, spoken or unknown"

/** An original_lang value: "" (unknown) or three letters a-z (ISO 639-3). */
bool hub_api_orig_lang_ok(const char *s);

/** The roles of every hub stream and the film's original language, for the version objects' `role` and
 *  status.profile.original_lang. */
typedef struct {
    uint8_t role[HUB_API_STREAMS_ALL]; /* per hub stream 1..16 (index stream - 1, as hub_api_stereo_t.channels):
                                          hub_api_role_t */
    char original_lang[4];             /* "" = unknown */
} hub_api_roles_t;

/** Nothing said: every stream HUB_API_ROLE_UNKNOWN, original_lang "". */
void hub_api_roles_unknown(hub_api_roles_t *out);

/* ------------------------------------------------------------------------- */
/* The panel: its answer, the change counter and its reads (control-api.md "The panel"; ADR-0041). Added         */
/* 2026-11-03 (contract/p4-ctl-panel). hub_api_panel.c                                                           */
/* ------------------------------------------------------------------------- */

#define HUB_API_PENDING_TOUCH_ONLY_TEXT "Only the hub's touchscreen can answer a hub confirmation."
#define HUB_API_PENDING_GONE_TEXT       "That request no longer waits."

/**
 * pending_answer's rule, in this order: not from the touchscreen = HUB_API_ERR_NOT_SUPPORTED (ADR-0006: a remote client
 * must not be able to answer itself, and it learns nothing about what waits); id 0 = HUB_API_ERR_BAD_ARG; not the request
 * that waits (waiting_id, 0 = none) = HUB_API_ERR_NOT_FOUND; else HUB_API_OK.
 */
hub_api_err_t hub_api_pending_answer_check(hub_api_origin_t from, uint32_t id, uint32_t waiting_id);

/**
 * Whether a taken action moves status.change_count: not a refused one (err), not a now_playing report that only moves
 * the position, not a caption_upload chunk before the last, not caption_live. (A screen sees those within its 5 s.)
 */
bool hub_api_change_by_action(hub_api_cmd_t cmd, hub_api_err_t err, bool np_changed, bool cc_complete);

#define HUB_API_CHANGE_LINKS 2  /* the S31s */
#define HUB_API_CHANGE_SLOTS 6  /* slots of each (LINK_MAX_SLOTS at most) */

/** What the modules report that a screen shows and that does not tick: all of it goes into the signature. */
typedef struct {
    bool usb_mounted;
    bool usb_card_decided;
    uint8_t usb_state;
    struct {
        uint8_t state;
        bool link_up;
        bool version_mismatch;
        uint8_t slot_state[HUB_API_CHANGE_SLOTS]; /* entries past the board's slots: 0 */
    } link[HUB_API_CHANGE_LINKS];
    bool mcast_running;
    bool mcast_link_up;
    uint16_t sent_all, paused_all, start_failed_all, laptop_all, quiet_all;
    uint16_t encoder_all, encoder_ended, stereo_all, stereo_sent;
    uint8_t source_all[HUB_API_STREAMS_ALL];
    uint8_t health_all[HUB_API_STREAMS_ALL];
    uint8_t encoder_state;
    uint16_t enc_kbps;
    bool card_mounted;
    bool card_read_only;
    uint8_t line_state, line_stream;
    int8_t line_level_db;
    bool line_muted;
    uint8_t querier_state;
    bool panel_present;
} hub_api_change_in_t;

/** The signature of what is in `in` (field by field, so padding does not count). */
uint32_t hub_api_change_sig(const hub_api_change_in_t *in);

/** Keeps the last signature. */
typedef struct {
    bool have;
    uint32_t sig;
} hub_api_change_t;

/** True when sig differs from the last one fed; never for the first. */
bool hub_api_change_feed(hub_api_change_t *c, uint32_t sig);

/** status.network.querier (ADR-0038; docs/network.md): "off", "standby", "active" and its line. */
#define HUB_API_QUERIER_TEXT_MAX 64 /* = HUB_NET_QUERIER_LINE_CAP */
typedef struct {
    uint8_t state; /* hub_net_querier_state_t's numbers */
    char text[HUB_API_QUERIER_TEXT_MAX];
} hub_api_querier_t;

/** "off", "standby", "active"; "?" outside. */
const char *hub_api_querier_state_name(int state);

/** status.panel. */
#define HUB_API_PANEL_SILENT_MS 2000u /* = link's LINK_PANEL_SILENCE_MS: not present after this long without a valid frame */
typedef struct {
    bool present;
    int32_t last_ms; /* how long ago a valid frame came; -1 = never since the boot */
} hub_api_panel_t;

/** heard_ms: when a valid frame last came (ms since the start), 0 = never. uint32 ms that wrap. */
void hub_api_panel_of(uint32_t heard_ms, uint32_t now_ms, hub_api_panel_t *out);

/** status.profile.auracast_layout: "A" or "S" (a value the profile cannot hold reads "A"). */
const char *hub_api_auracast_layout_name(const show_profile_t *p);

#ifdef __cplusplus
}
#endif
