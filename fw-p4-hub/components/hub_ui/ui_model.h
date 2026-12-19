/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_model - everything the touchscreen can show, as LVGL subjects (docs/ui.md, "Themes").
 *
 * The model reads the hub's status snapshots at 5 Hz (transmitter and Wi-Fi lines at 1 Hz),
 * derives what the screen needs (peak hold, rates per minute, badge texts, route texts) and
 * publishes every item as an LVGL subject. Themes only bind widgets to these subjects; they never
 * read the hub. A subject notifies its widgets only when its value changes.
 *
 * Adding a new item: one line in UI_MODEL_FIELDS below (I for a number, S for a text, with a
 * comment saying what it means), and the line in ui_model.c that sets it. Every theme can then
 * show it with one ui_bind_*() call (ui_kit.h) or its own observer on ui_subject(UI_<ID>, index).
 * Private to hub_ui.
 */
#pragma once

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "audio_hub.h"
#include "hub_link.h"
#include "hub_ui.h"
#include "lvgl.h"
#include "sdkconfig.h"
#include "show_profile.h"
#include "ui_np.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The product's names in what the operator reads (the decision of 2026-10-04, docs/ui.md
 * "Names on the screen"): the full name on About and at a first mention, the short name elsewhere.
 * The two S31 boards are "transmitter modules" A and B. Identifiers, log tags and files keep "hub". */
#define UI_PRODUCT_NAME  "EcoFrames Inclusia Hub"
#define UI_PRODUCT_SHORT "Inclusia"

#define UI_NB SHOW_MAX_BROADCASTS /* per broadcast: index 0..3 = profile [broadcast.1..4] */
#define UI_NL HUB_LINKS           /* per S31: index 0 = board A (S31 #1), 1 = board B (S31 #2) */
/* The plan's phone-only streams (ADR-0019, ADR-0025), listed in stream order, UI_PS_PER_PAGE to a page. Their
 * fields have UI_NPS entries, one page's: the PHONE ONLY page on show (ui_model_phone_page()). The LVGL heap
 * holds every subject: twelve sets of fields, or two, left a slide between two pages no room. */
#define UI_PS_MAX       SHOW_MAX_PHONE_STREAMS_ALL /* listed phone-only streams, at most */
#define UI_PS_PER_PAGE  4
#define UI_PS_PAGES_MAX ((UI_PS_MAX + UI_PS_PER_PAGE - 1) / UI_PS_PER_PAGE)
#define UI_NPS          UI_PS_PER_PAGE

/* Severity of a state, for colour: each theme maps these to its own colours. */
typedef enum { UI_LEVEL_NEUTRAL = 0, UI_LEVEL_OK, UI_LEVEL_WARN, UI_LEVEL_ERROR, UI_LEVELS } ui_level_t;

typedef enum { UI_USB_UNPLUGGED = 0, UI_USB_NO_STREAM, UI_USB_BUFFERING, UI_USB_STREAMING } ui_usb_t;

/* On-air state of one broadcast, as the owning S31 reports it (bcast.air). */
typedef enum {
    UI_AIR_DISABLED = 0, /* disabled in the profile */
    UI_AIR_NO_BOARD,     /* the profile names no valid board */
    UI_AIR_NO_LINK,      /* link to the S31 lost: it keeps broadcasting with its last settings */
    UI_AIR_WAITING,      /* link up, no fresh STATUS yet (handshake, configuring): see bcast.badge */
    UI_AIR_OFF,
    UI_AIR_STARTING,
    UI_AIR_ON_AIR,
    UI_AIR_ERROR,
} ui_air_t;

#define UI_MONITOR_BROADCAST 100 /* UI_MONITOR = UI_MONITOR_BROADCAST + i: local listening to broadcast i */

#define UI_METER_FLOOR_DB (-60.0f) /* meters: 0 = this level or below, UI_METER_MAX = 0 dBFS */
#define UI_METER_MAX      600      /* 0.1 dB steps */

/*
 * The field list. I(ID, COUNT, INIT, "name") is an int32 subject, S(ID, SIZE, COUNT, INIT,
 * "name") a text subject of SIZE bytes (terminator included). COUNT is 1, UI_NB, UI_NL or UI_NPS.
 * INIT is the value before the first refresh. "name" identifies the field outside the code
 * (dumps, a future file-based theme). Append new fields anywhere; ids are internal.
 */
#define UI_MODEL_FIELDS(I, S)                                                                                         \
    /* ---- mode, uptime ---- */                                                                                     \
    I(SHOW_MODE, 1, 0, "mode.show")               /* 1 = show mode (settings locked, p.37), 0 = setup */             \
    I(UPTIME_S, 1, 0, "uptime.s")                 /* seconds since boot */                                           \
    S(UPTIME_TEXT, 24, 1, "up 00:00:00", "uptime.text") /* "up hh:mm:ss" */                                          \
    /* ---- laptop USB audio ---- */                                                                                 \
    I(USB_STATE, 1, 0, "usb.state")               /* ui_usb_t */                                                     \
    I(USB_UNDERRUNS, 1, 0, "usb.underruns")       /* blocks the FIFO could not fill while running */                \
    I(USB_FIFO_US, 1, 0, "usb.fifo_us")           /* USB FIFO level, microseconds */                                 \
    I(USB_FEEDBACK_MHZ, 1, 0, "usb.feedback_mhz") /* feedback rate sent to the laptop, millihertz */                 \
    S(USB_SHORT, 32, 1, "USB", "usb.short")       /* "USB streaming", "USB buffering", "NO LAPTOP", ... */           \
    S(USB_DETAIL, 96, 1, "", "usb.detail")        /* "FIFO 8.1 ms · 0 underruns", "silence on air" */                \
    I(USB_LEVEL, 1, UI_LEVEL_NEUTRAL, "usb.level") /* OK streaming, WARN buffering / no stream, ERROR no laptop */    \
    I(USB_CHANNELS, 1, 4, "usb.channels")         /* this boot's USB card: 4 or 8 channels (ADR-0009, -0011) */      \
    I(USB_AUTO, 1, 0, "usb.auto")                 /* 1 = usbauto: the laptop's port picks the card (ADR-0011) */     \
    I(USB_DECIDED, 1, 1, "usb.decided")           /* 0 = usbauto, no laptop has talked yet (8 ch provisional) */     \
    S(USB_CARD, 160, 1, "", "usb.card")            /* "8 ch on USB-A port 1 · sound card ...", "Waiting for ..." */   \
    S(USB_HINT, 160, 1, "", "usb.hint")            /* usbauto on H2: "8 channels: laptop on USB-A port 1, ..." */     \
    I(USB_HINT_SHOWN, 1, 0, "usb.hint_shown")     /* 1 = usb.hint is not "" */                                       \
    /* ---- show profile ---- */                                                                                     \
    S(PROFILE_NAME, SHOW_NAME_MAX, 1, "", "profile.name")                                                            \
    I(PROFILE_DELAY_MS, 1, 0, "profile.delay_ms") /* extra delay of every broadcast */                               \
    S(RELOAD_TEXT, 256, 1, "", "profile.reload_text") /* result of the last "reload from microSD" */                 \
    I(RELOAD_LEVEL, 1, UI_LEVEL_NEUTRAL, "profile.reload_level") /* OK loaded, ERROR failed, WARN not in show mode */ \
    /* ---- operator settings held by the UI (they survive a theme switch) ---- */                                   \
    I(ROUTING_TEST, 1, 0, "tools.routing_test")   /* 1 = identification beeps requested */                           \
    I(MONITOR, 1, 0, "tools.monitor")             /* local listening: 0 = off, n = USB ch n, or a broadcast */       \
    I(MONITOR_VOLUME, 1, 60, "tools.monitor_volume") /* its speaker volume, 0..100 % */                              \
    S(MONITOR_NOTE, 112, 1, "", "tools.monitor_note") /* "Inclusia has no speaker output", "Nothing plays: ..." */    \
    I(MONITOR_NOTE_SHOWN, 1, 0, "tools.monitor_note_shown") /* 1 = MONITOR_NOTE is not empty */                      \
    I(BRIGHTNESS, 1, CONFIG_HUB_UI_BRIGHTNESS, "display.brightness") /* backlight, 5..100 % */                       \
    I(THEME, 1, 0, "display.theme")               /* index of the active theme (ui_theme.h) */                       \
    I(LANG, 1, 0, "display.lang")                 /* the language the screen should use: a pack (ui_lang.h) */       \
    I(ROUTE_CHANGE, 1, 0, "route.change")         /* 1 = this hub can change routes (hub_ui_ops_t.set_route) */      \
    I(ROUTES_CHANGED, 1, 0, "route.changed")      /* broadcasts whose live route differs from the profile's */       \
    I(ROUTE_RESET_SHOWN, 1, 0, "route.reset_shown") /* 1 = offer "back to the profile's routes" */                   \
    /* ---- hub confirmation (ADR-0006): a request from another front end waits for a tap here ---- */             \
    I(PENDING_ID, 1, 0, "pending.id")             /* the waiting request (hub_ui_pending_t.id), 0 = none */          \
    S(PENDING_WHO, 96, 1, "", "pending.who")      /* who asks: "cable hubctl", "lan 192.168.50.20 op-app/0.2" */     \
    S(PENDING_WHAT, 96, 1, "", "pending.what")    /* what it asks: "Leave show mode" */                              \
    S(PENDING_LEFT, 32, 1, "", "pending.left")    /* "42 s left" before it expires by itself */                      \
    /* ---- all broadcasts together ---- */                                                                          \
    S(AIR_TEXT, 40, 1, "-", "air.text")           /* "ON AIR", "ON AIR 3/4", "OFF AIR", "NO BROADCASTS" */           \
    I(AIR_LEVEL, 1, UI_LEVEL_NEUTRAL, "air.level") /* OK all enabled on air, WARN some, NEUTRAL none */              \
    /* ---- one per broadcast (UI_NB) ---- */                                                                        \
    S(BC_SHORT, 12, UI_NB, "", "bcast.short")     /* last word of the name ("INT"), for tight spaces */              \
    S(BC_BOARD_TEXT, 12, UI_NB, "", "bcast.board_text") /* "A · L" */                                                \
    S(BC_MCAST, 160, UI_NB, "", "bcast.mcast")    /* its Wi-Fi stream: "hub · 50 pkt/s · errors 0 · 14 phones" */    \
    I(BC_MCAST_LEVEL, UI_NB, UI_LEVEL_NEUTRAL, "bcast.mcast_level") /* its source: WARN late / quiet, ERROR overload */ \
    S(BC_NAME, SHOW_BCAST_NAME_MAX, UI_NB, "", "bcast.name") /* Broadcast_Name, "" when unused */                    \
    I(BC_ENABLED, UI_NB, 0, "bcast.enabled")                                                                         \
    S(BC_LANG, SHOW_LANG_MAX, UI_NB, "", "bcast.lang") /* ISO 639-3 */                                               \
    I(BC_BOARD, UI_NB, 0, "bcast.board")          /* 'A' or 'B' (character code), 0 = none */                        \
    I(BC_SIDE, UI_NB, 0, "bcast.side")            /* slot on that board: 0 = L, 1 = R */                             \
    I(BC_USB_CH, UI_NB, 0, "bcast.usb_ch")        /* laptop channel in the profile, 1-based */                       \
    I(BC_ROUTE_CH, UI_NB, -1, "bcast.route_ch")   /* USB channel it plays now, 0-based; -1 = silence (ADR-0009) */   \
    I(BC_ROUTE_CH2, UI_NB, -1, "bcast.route_ch2") /* the second channel of a mono mix; -1 = no mix */                \
    S(BC_ROUTE, 24, UI_NB, "-", "bcast.route")    /* "USB 3", "USB 3+4", "off" */                                    \
    S(BC_ROUTE_TEXT, 48, UI_NB, "-", "bcast.route_text") /* "USB 3+4 · mono -6 dB", "off · silence" */              \
    I(BC_ROUTE_CHANGED, UI_NB, 0, "bcast.route_changed") /* 1 = the live route differs from the profile's */        \
    S(BC_ROUTE_PROFILE, 24, UI_NB, "", "bcast.route_profile") /* the profile's route: "USB 2" */                     \
    I(BC_FINDING, UI_NB, 0, "bcast.finding")      /* 1 = a routing-check finding to show (not dismissed) */          \
    I(BC_FINDING_SUG_CH, UI_NB, -1, "bcast.finding_sug_ch") /* its suggested route; -1 = none */                    \
    I(BC_FINDING_SUG_CH2, UI_NB, -1, "bcast.finding_sug_ch2") /* second channel of a suggested mix, or -1 */         \
    S(BC_FINDING_TEXT, 192, UI_NB, "", "bcast.finding_text") /* the sentence (hub_ui_finding_t.text) */             \
    S(BC_ROUTE_NOTE, 192, UI_NB, "", "bcast.route_note") /* the finding, else "changed · profile: USB 2", else "" */ \
    I(BC_ROUTE_NOTE_SHOWN, UI_NB, 0, "bcast.route_note_shown") /* 1 = BC_ROUTE_NOTE is not empty */                \
    I(BC_LISTEN, UI_NB, 0, "bcast.listen")        /* 1 = local listening plays this broadcast (UI_MONITOR) */        \
    S(BC_PROGRAM, SHOW_PROGRAM_INFO_MAX, UI_NB, "", "bcast.program") /* Program_Info, or the language name */        \
    I(BC_AIR, UI_NB, UI_AIR_DISABLED, "bcast.air") /* ui_air_t */                                                    \
    S(BC_BADGE, 40, UI_NB, "-", "bcast.badge")    /* "ON AIR", "NO LINK", "handshake", ... */                        \
    I(BC_BADGE_LEVEL, UI_NB, UI_LEVEL_NEUTRAL, "bcast.badge_level")                                                  \
    I(BC_METER_RMS, UI_NB, 0, "bcast.meter_rms")  /* 0..UI_METER_MAX */                                              \
    I(BC_METER_PEAK, UI_NB, 0, "bcast.meter_peak") /* held peak: 1.5 s hold, then 20 dB/s fall */                    \
    I(BC_METER_LEVEL, UI_NB, UI_LEVEL_OK, "bcast.meter_level") /* WARN above -6 dBFS peak, ERROR above -1 */         \
    S(BC_LEVEL_TEXT, 96, UI_NB, "-", "bcast.level_text") /* "RMS -20.8 dBFS   peak -1.7", + " · 14 phones" */       \
    S(BC_RMS_DB, 12, UI_NB, "--", "bcast.rms_db") /* the RMS level alone: "-20.8", "--" without signal */            \
    S(BC_METER_NOTE, 72, UI_NB, "", "bcast.meter_note") /* "peak -1.7 dBFS", "no USB audio"; + " · 14 phones" */    \
    I(BC_CLIP, UI_NB, 0, "bcast.clip")            /* 1 until 2 s after a clip in what it carries (out_clipping) */  \
    I(BC_SILENT, UI_NB, 0, "bcast.silent")        /* 1 while the router's silence detector fires on a stream */      \
    /* ---- one per S31 (UI_NL) ---- */                                                                              \
    I(TX_LINK_UP, UI_NL, 0, "tx.link_up")                                                                            \
    S(TX_STATE, 32, UI_NL, "", "tx.state")        /* hub_link_state_name(): "handshake", "ready", ... */             \
    S(TX_BADGE, 40, UI_NL, "-", "tx.badge")       /* "READY", "CONFIGURING", "NO LINK", "VERSION MISMATCH" */        \
    I(TX_LEVEL, UI_NL, UI_LEVEL_NEUTRAL, "tx.level") /* OK ready, WARN handshake / configuring / no link */          \
    S(TX_LINK, 160, UI_NL, "-", "tx.link")        /* "up · 0 link drops · 3 retransmits · 0 rejected" */            \
    S(TX_FIRMWARE, 96, UI_NL, "-", "tx.firmware") /* "0.1.0 · role A · chip v0.1" */                                 \
    S(TX_BT, 24, UI_NL, "-", "tx.bt")             /* public Bluetooth address */                                     \
    S(TX_INPUT, 128, UI_NL, "-", "tx.input")       /* "locked · ring 20.0 ms · drift +12.291 ppm" */                  \
    S(TX_RATES, 144, UI_NL, "-", "tx.rates")       /* "slips 35.0/min · inserts 0.0/min · resets 0" */                \
    S(TX_CPU, 128, UI_NL, "-", "tx.cpu")           /* "encoder 22 % · other 9 % · heap 183512 B" */                   \
    S(TX_SLOTS, 320, UI_NL, "-", "tx.slots")      /* one line per slot: "ON AIR · sent 7050 · late 0" */             \
    S(TX_EVENT, 96, UI_NL, "-", "tx.event")       /* last event, or "-" */                                           \
    /* ---- Wi-Fi multicast ---- */                                                                                  \
    I(MCAST_ETH_UP, 1, 0, "mcast.eth_up")                                                                            \
    I(MCAST_RUNNING, 1, 0, "mcast.running")                                                                          \
    S(MCAST_STATE, 64, 1, "-", "mcast.state")     /* "Ethernet up · sending", "off in the profile" */                \
    I(MCAST_LEVEL, 1, UI_LEVEL_NEUTRAL, "mcast.level") /* OK sending, WARN enabled but not sending, NEUTRAL off */    \
    I(MCAST_DROPPED, 1, 0, "mcast.dropped")       /* audio blocks the sender dropped */                              \
    /* ---- phones listening with a direct copy (ADR-0014); nothing while direct copies are off ---- */            \
    I(DIRECT_ON, 1, 0, "direct.on")               /* 1 = the hub offers direct copies now */                         \
    I(BC_PHONES, UI_NB, 0, "bcast.phones")        /* phones listening to this broadcast (its language) */            \
    S(DIRECT_TEXT, 224, 1, "", "direct.text")     /* "Phones listening: 37 (most 52, room for 100)." */              \
    I(DIRECT_LEVEL, 1, UI_LEVEL_NEUTRAL, "direct.level") /* WARN: full, or phones were just refused for it */    \
    /* ---- the direct-copies setting (info.direct; hub_ui_ops_t.get_direct_setting), fixed per boot ---- */      \
    I(DIRECT_SETTING_SHOWN, 1, 0, "direct.setting_shown") /* 1 = the hub reports its setting */                     \
    S(DIRECT_SETTING, 112, 1, "", "direct.setting") /* "On · control.ini · up to 100 phones", "Off · build default" */ \
    S(DIRECT_SETTING_NOTE, 224, 1, "", "direct.setting_note") /* refused control.ini values, a warning; or "" */    \
    I(DIRECT_SETTING_NOTE_SHOWN, 1, 0, "direct.setting_note_shown") /* 1 = DIRECT_SETTING_NOTE is not "" */          \
    /* ---- the microSD card (status.microsd; hub_ui_ops_t.get_card) ---- */                                         \
    S(CARD_NOTE, 224, 1, "", "card.note")         /* "No microSD card: ...", the read-only text, or "" (all well) */ \
    I(CARD_NOTE_SHOWN, 1, 0, "card.note_shown")   /* 1 = CARD_NOTE is not "" */                                      \
    /* ---- now playing (ADR-0017): the Show Player's report (hub_ui_ops_t.get_now_playing; ui_np.h) ---- */       \
    I(NP_SHOWN, 1, 0, "np.shown")                 /* 1 = a player reports (or did: stale); 0 = no strip at all */    \
    I(NP_STALE, 1, 0, "np.stale")                 /* 1 = no report for 5 s: greyed, np.info says so */               \
    S(NP_STATE, 48, 1, "", "np.state")            /* "PLAYING", "BLACKOUT", "HOLDING PICTURE", "ARMED · LATE" */    \
    I(NP_STATE_LEVEL, 1, UI_LEVEL_NEUTRAL, "np.state_level") /* OK playing, WARN paused / armed, ERROR blackout */   \
    S(NP_TITLE, UI_NP_TITLE_LEN, 1, "", "np.title") /* the film's name (its id if the fonts lack its script) */     \
    I(NP_TEXT_LEVEL, 1, UI_LEVEL_OK, "np.text_level") /* OK fresh, NEUTRAL stale (greyed) */                        \
    S(NP_INFO, UI_NP_INFO_LEN, 1, "", "np.info")  /* "Next: Salt at 21:00 · film 1 of 5 · ...", the alarm, stale */  \
    I(NP_INFO_LEVEL, 1, UI_LEVEL_NEUTRAL, "np.info_level") /* WARN: the alarm, two players, not reporting */        \
    S(NP_BIG, 16, 1, "", "np.big")                /* "1:29:54" left, or the countdown to a timed start */           \
    S(NP_BIG_LABEL, 32, 1, "", "np.big_label")    /* "LEFT", "STARTS IN", "LATE BY", "" */                           \
    I(NP_BIG_LEVEL, 1, UI_LEVEL_OK, "np.big_level") /* OK, WARN armed, ERROR late, NEUTRAL stale / nothing */         \
    S(NP_TIME, 40, 1, "", "np.time")              /* "TC 00:02:05:10", "elapsed 0:02:05", "" without a film */      \
    I(NP_PROGRESS, 1, 0, "np.progress")           /* 0..1000 of the end (out point, else duration) */               \
    I(NP_PROGRESS_SHOWN, 1, 0, "np.progress_shown") /* 1 = a film with a known end */                              \
    /* ---- the film audio plan (ADR-0025, ADR-0023; hub_ui_ops_t.get_plan): the phone streams of this film ---- */ \
    I(PLAN_SHOWN, 1, 0, "plan.shown")             /* 1 = the hub reports its plan (fixed per boot: get_plan) */     \
    S(PLAN_TEXT, 224, 1, "", "plan.text")         /* "6 phone streams - 96 kbit/s (by stream count); 4 by the ..." */ \
    I(PLAN_LEVEL, 1, UI_LEVEL_NEUTRAL, "plan.level") /* OK, WARN a stream quiet, ERROR the hub overloads */          \
    S(PLAN_NOTE, 256, 1, "", "plan.note")         /* "Quiet, no laptop frames: Cinema FR." ...; "" when all is well */ \
    I(PLAN_NOTE_SHOWN, 1, 0, "plan.note_shown")   /* 1 = PLAN_NOTE is not "" */                                      \
    S(PLAN_SETTING, 192, 1, "", "plan.setting")   /* the profile's keys: "Phone streams: hub encodes up to 8 ..." */ \
    /* ---- phone-only streams (ADR-0019): [phone.1..12], the hub's streams 5..16, sent to phones only. Only    \
     * the plan's are listed (ADR-0025 point 6: the enabled ones; the plan switches the others off), in  \
     * stream order; their own pages of four (the entries show the page on show) while there is one ---- */  \
    I(PS_SHOWN, 1, 0, "phone.shown")              /* 1 = a phone-only stream is listed */                            \
    I(PS_PAGES, 1, 0, "phone.pages")              /* pages of UI_PS_PER_PAGE listed streams: 0..UI_PS_PAGES_MAX */   \
    I(PS_LISTED, UI_NPS, 0, "phone.listed")       /* 1 = this entry shows a stream (its page has one there) */       \
    S(PS_SUMMARY, 160, 1, "", "phone.summary")     /* all of them: "4 on the phones · errors 0 · 21 phones" */        \
    I(PS_SUMMARY_LEVEL, 1, UI_LEVEL_NEUTRAL, "phone.summary_level") /* OK all sent, WARN one waits */              \
    S(PS_NAME, SHOW_BCAST_NAME_MAX, UI_NPS, "", "phone.name") /* its name in the phones' list, "" when unused */     \
    S(PS_PROGRAM, SHOW_PROGRAM_INFO_MAX, UI_NPS, "", "phone.program") /* Program_Info, or the language name */      \
    S(PS_ROUTE, 80, UI_NPS, "", "phone.route")    /* its USB route and source: "USB 5", "USB 5+6 · laptop: late" */  \
    I(PS_SOURCE_LEVEL, UI_NPS, UI_LEVEL_NEUTRAL, "phone.source_level") /* WARN late / quiet, ERROR overload */   \
    S(PS_BADGE, 40, UI_NPS, "-", "phone.badge")   /* "ON PHONES", "WAITING", "QUIET", "OVERLOAD", "ENABLED" */       \
    I(PS_BADGE_LEVEL, UI_NPS, UI_LEVEL_NEUTRAL, "phone.badge_level")                                                 \
    I(PS_METER_RMS, UI_NPS, 0, "phone.meter_rms") /* its phone feed (audio_hub phone_*), as bcast.meter_rms */      \
    I(PS_METER_PEAK, UI_NPS, 0, "phone.meter_peak")                                                                  \
    I(PS_METER_LEVEL, UI_NPS, UI_LEVEL_OK, "phone.meter_level")                                                      \
    S(PS_LEVEL_TEXT, 96, UI_NPS, "", "phone.level_text") /* as bcast.level_text; "off" while not enabled */        \
    S(PS_RMS_DB, 12, UI_NPS, "--", "phone.rms_db")                                                                   \
    S(PS_METER_NOTE, 72, UI_NPS, "", "phone.meter_note") /* as bcast.meter_note; "off" while not enabled */        \
    I(PS_CLIP, UI_NPS, 0, "phone.clip")           /* 1 until 2 s after a clip in what it carries */                  \
    I(PS_SILENT, UI_NPS, 0, "phone.silent")       /* 1 while the router's silence detector fires on it */

typedef enum {
#define UI_ENUM_I(id, count, init, name) UI_##id,
#define UI_ENUM_S(id, size, count, init, name) UI_##id,
    UI_MODEL_FIELDS(UI_ENUM_I, UI_ENUM_S)
#undef UI_ENUM_I
#undef UI_ENUM_S
    UI_FIELDS
} ui_field_t;

/*
 * The fields of one kind of stream, for a theme that shows the broadcasts and the phone-only streams
 * (ADR-0019) the same way, index 0..3 in either: ui_bc_fields (UI_BC_*) and ui_ps_fields (UI_PS_*). A
 * field the kind does not have is UI_FIELDS: a phone-only stream has no routing-check finding, a
 * broadcast's tile shows no route.
 */
typedef struct {
    ui_field_t name, program, badge, badge_level;
    ui_field_t meter_rms, meter_peak, meter_level, level_text, rms_db, meter_note, clip, silent;
    ui_field_t finding; /* 1 = a routing-check finding (UI_BC_FINDING) */
    ui_field_t route;   /* its USB route as text (UI_PS_ROUTE) */
    ui_field_t listed;  /* 1 = shown: an enabled broadcast (UI_BC_ENABLED), a listed phone-only stream (UI_PS_LISTED) */
} ui_stream_fields_t;

extern const ui_stream_fields_t ui_bc_fields, ui_ps_fields;

/** Create the subjects and read the first snapshot. Call once, in the LVGL task, before any theme. */
void ui_model_init(const hub_ui_ops_t *ops);

/** Read the hub and update the subjects (the 5 Hz timer). */
void ui_model_refresh(void);

/** The language changed (ui_lang.h): every text the model writes again, now. */
void ui_model_relabel(void);

/** Read the now-playing report again while a film runs (np.time, np.big, np.progress), for a timecode
 *  that counts its frames: the 40 ms timer. Nothing (no hub call) while no film runs. */
void ui_model_refresh_now_playing(void);

/** Phone-only page `page` (0..UI_PS_PAGES_MAX-1) is the one on show: the UI_PS_* entries show its streams from
 *  now on, filled at once. A theme calls it when it builds such a page and when a slide or a jump ends on one
 *  (while two pages slide, both show the one built last). Returns the first entry, 0. */
int ui_model_phone_page(int page);

/** Hub stream k's state on the phones (0-based: 0..3 the broadcasts', 4..15 the phone-only ones) in the screen's language:
 *  "ON PHONES", "WAITING", "QUIET", "OVERLOAD", "ENABLED". */
const char *ui_model_stream_state(int k, ui_level_t *level);

/** The hub's stream number (5..16) of the j-th listed phone-only stream (0-based, stream order); 0 = none. */
int ui_model_phone_stream(int j);

/** The live profile as the model last read it (once a second). */
const show_profile_t *ui_model_profile(void);

/** Read the route and the finding of broadcast `index` again now (after a change), not at the next poll. */
void ui_model_update_route(int index);

/** Local listening plays `value` (UI_MONITOR: 0 = off, n = USB ch n, UI_MONITOR_BROADCAST + i =
 * broadcast i): sets UI_MONITOR and each UI_BC_LISTEN. */
void ui_model_set_monitor(int32_t value);

/** The operator answered the waiting request (UI_PENDING_ID): the dialog closes now, the request
 * stays hidden while the hub still reports it, and the profile (show mode) is read again at once. */
void ui_model_pending_answered(void);

/** audio_hub's stats now, with the bench driver's synthetic levels while they are on. */
void ui_model_read_audio(audio_hub_stats_t *out);

/** The bench driver only (CONFIG_HUB_UI_PERF_DRIVER, ui_perf.c): the meters show synthetic levels instead of the hub's
 *  (no audio is needed to measure live updates); the levels change every 100 ms. */
void ui_model_perf_meters(bool on);
/** With ui_model_perf_meters(true): the streams' meters and their texts again, now (the driver's 10 Hz). */
void ui_model_perf_tick(void);

/**
 * A route as text: "USB 3", "USB 3+4" or "off"; with `detail` "USB 3+4 · mono -6 dB" and
 * "off · silence". ch < 0 = silence, ch2 < 0 = no mix (channels 0-based).
 */
void ui_route_text(int ch, int ch2, bool detail, char *out, size_t size);

/**
 * The subject of field `f`, entry `index` (0 for single fields). An invalid pair returns a
 * spare subject that nothing updates (and logs once), so a theme bug cannot crash.
 */
lv_subject_t *ui_subject(ui_field_t f, int index);

int32_t ui_get_int(ui_field_t f, int index);
const char *ui_get_str(ui_field_t f, int index);
void ui_set_int(ui_field_t f, int index, int32_t v);
void ui_set_str(ui_field_t f, int index, const char *s); /* notifies only when the text changes */
void ui_set_strf(ui_field_t f, int index, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

/** A text longer than field `f` holds was cut (at a whole character) since the start: a translation or a
 *  name that does not fit its buffer (the preview's fit audit reports it). */
bool ui_field_was_cut(ui_field_t f);

/** Field metadata: "name", entries (1, UI_NB or UI_NL) and whether it is text. */
const char *ui_field_name(ui_field_t f);
int ui_field_count(ui_field_t f);
bool ui_field_is_text(ui_field_t f);

#ifdef __cplusplus
}
#endif
