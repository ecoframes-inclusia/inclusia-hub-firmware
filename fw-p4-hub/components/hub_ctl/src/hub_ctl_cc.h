/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_ctl's side of net_mcast's caption API (ADR-0026; docs/multicast.md "The hub's side: captions", control-api.md
 * "Captions on phones"): the calls hub_ctl makes for caption_upload, caption_delete, caption_live and every
 * now_playing report it takes, the mapping of net_mcast's answers to the API's, and status.captions from net_mcast's
 * stats. Apart from hub_ctl.c so the host tests check it with net_mcast's three calls faked (test/test_hub_ctl_cc.c).
 * No lock, no state: hub_ctl.c calls these under its lock. `build`: this firmware sends captions
 * (CONFIG_HUB_MCAST_CAPTIONS); false: nothing is called and the actions are NOT_SUPPORTED.
 * Added 2026-10-29 (p4-ctl/captions-wiring).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_api.h"
#include "hub_ctl.h"
#include "net_mcast.h"
#include "net_proto.h"

/* The message of the caption actions in a build without captions (NOT_SUPPORTED; info.captions.accepts false). */
#define HUB_CTL_CC_OFF_TEXT "Captions: this hub's firmware does not send them (HUB_MCAST_CAPTIONS off)."

/* The message of an audio description list (kind 4 ad) in a build that cannot send one (NOT_SUPPORTED; info.captions.
 * kinds without "ad"). Added 2026-10-29 (contract/p4-ctl-captions-ad). */
#define HUB_CTL_CC_AD_OFF_TEXT "Captions: this hub's firmware does not send audio description lists (kind ad)."

/* This build sends AD lists: net_proto has NP_CAPTION_KIND_AD (p4-mcast, contract/p4-mcast-captions-ad). */
#ifdef NP_CAPTION_HAS_AD
#define HUB_CTL_CC_AD_BUILD true
#else
#define HUB_CTL_CC_AD_BUILD false
#endif

/* The message of a live cue net_mcast cannot queue now (BUSY): 4 cues wait for its sender task. */
#define HUB_CTL_CC_LIVE_BUSY_TEXT "Live cues: the hub is still sending the last ones; try again in a moment."

/**
 * A complete list for `session` (1..8) goes on air: net_mcast_caption_set(session, label, list, len). HUB_API_OK; a
 * list net_mcast refuses is HUB_API_ERR_INVALID with msg "caption list: <np_caption_error_name(info.error)> at byte
 * <info.offset>" (control-api.md "The upload"), a session it refuses BAD_ARG ("session: 1..8"), no memory BUSY ("No
 * memory for this caption list."), anything else NOT_SUPPORTED. !build: NOT_SUPPORTED, nothing called. msg may be NULL.
 */
hub_api_err_t hub_ctl_cc_list(bool build, uint8_t session, const char *label, const uint8_t *list, size_t len,
                              char *msg, size_t cap);

/**
 * The list's kind against the build (control-api.md "Audio description lists"): an AD list (header byte 7 =
 * HUB_API_CC_AD) when !ad_build is HUB_API_ERR_NOT_SUPPORTED with HUB_CTL_CC_AD_OFF_TEXT; any other list (or one too
 * short to have a kind) HUB_API_OK. hub_ctl_cc_list() calls it with HUB_CTL_CC_AD_BUILD before net_mcast. msg may be
 * NULL. Added 2026-10-29.
 */
hub_api_err_t hub_ctl_cc_kind_check(bool ad_build, const uint8_t *list, size_t len, char *msg, size_t cap);

/** The session ends on the phones (three SAP deletions): net_mcast_caption_set(session, NULL, NULL, 0). As above. */
hub_api_err_t hub_ctl_cc_end(bool build, uint8_t session);

/**
 * A live cue of caption_live in language `lang` with the session's menu name `label`: net_mcast_caption_live(lang,
 * label, rq->cue_kind, speaker, line1, line2, rq->show_ms) ("" speaker or line2 as NULL); rq->clear: line1 NULL (the
 * live cue removed). HUB_API_OK; text or a language net_mcast refuses: BAD_ARG with *field ("lang" or "line1") and
 * msg; 4 cues waiting: BUSY (HUB_CTL_CC_LIVE_BUSY_TEXT). !build: NOT_SUPPORTED, nothing called. field, msg may be NULL.
 */
hub_api_err_t hub_ctl_cc_live(bool build, const char *lang, const char *label, const hub_api_cc_req_t *rq,
                              const char **field, char *msg, size_t cap);

/**
 * The report net_mcast gets from a now_playing report hub_ctl took (control-api.md "The film position"): state as
 * status.captions.timeline (playing and blackout play, paused is paused, every other state, off included, is stopped);
 * film and position_ms as reported (the media time of the sample at usb_pos, NOT moved on by the hub's clock), both 0
 * when stopped or without a film (net_mcast refuses film 0 while not stopped); rate while playing (0 when not: net_mcast
 * reads 0 as 1.0); reason as reported (off: stop); epoch and usb_pos as reported: the player's own count of the frames
 * it wrote to the hub's USB card since that card stream E started (ADR-0023 "Positions and epochs"); the hub does not
 * compute them, net_mcast places N on its tap (epoch 0: by the report's arrival, "approx").
 */
void hub_ctl_cc_report_of(const hub_api_np_report_t *rep, net_mcast_caption_report_t *out);

/** hub_ctl_cc_report_of(), then net_mcast_caption_position(). Its esp_err_t; !build: ESP_ERR_NOT_SUPPORTED, nothing
 *  called. */
esp_err_t hub_ctl_cc_position(bool build, const hub_api_np_report_t *rep);

/**
 * status.captions / info.captions from net_mcast's stats `st` (its cc_* fields), over out's sessions as hub_ctl
 * stored them: accepts = build; on_air = build, net_mcast sends captions (cc_on) and runs; a list session's air
 * on_air while net_mcast announces that session with a list (cc_sessions & cc_lists), a live session's while it
 * announces it or any session without a list (net_mcast puts a new live language in its first free session); the
 * timeline's approx also when net_mcast placed the last report by its arrival (cc_approx); out->net = the counters;
 * kind_ad = build and HUB_CTL_CC_AD_BUILD. !build: accepts, on_air and kind_ad false, every session waiting,
 * out->net zeros.
 */
void hub_ctl_cc_air(bool build, const net_mcast_stats_t *st, hub_ctl_captions_t *out);
