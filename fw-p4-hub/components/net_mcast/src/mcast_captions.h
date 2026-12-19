/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Captions on phones (ADR-0026; docs/multicast.md "Captions on phones", "The hub's side: captions"): the pure part of
 * net_mcast's caption sessions, host-tested (test/test_mcast_captions.c). net_mcast.c keeps the lists' memory (PSRAM),
 * the sockets, the clock and the hand-over from the callers' tasks; everything here runs in the sender task.
 * A session (1..8) is one cue list (subtitles or SDH, one language) or live cues only; it is announced by SAP with its
 * own SDP (np_caption_sdp_build) next to the audio streams. The carousel sends the lists' pieces in turn, about
 * NP_CAPTION_PIECES_PER_S for all sessions together; the timeline is made from the player's latest position report,
 * placed on the tap index, and sent on every session's group about once a second and three times on an event; a live
 * cue is sent three times, 100 ms apart. Direct copies that ask get the same messages, and the pieces at their own pace.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_proto.h"

#define MCAST_CC_SESSIONS NP_CAPTION_MAX_SESSIONS /* 8 */
#define MCAST_CC_DELETES  3                       /* SAP deletions of a session that ended: at once, then 2 ticks */
#define MCAST_CC_CREDIT   1000000u                /* one piece in the carousel's credit (pieces x 1e6) */
#define MCAST_CC_BURST    2u                      /* at most this many pieces in one cycle */

typedef struct {
    bool on;                        /* announced: it has a list, or live cues */
    uint8_t kind;                   /* np_caption_kind_t */
    char lang[4];                   /* ISO 639-3 */
    char label[NP_CAPTION_LABEL_MAX + 1];
    const uint8_t *list;            /* the caller's buffer (NULL for a live session); handed back when replaced */
    uint32_t size, film, count;
    uint64_t hash;
    uint16_t pieces;
    uint16_t next;                  /* the carousel: the next piece of this session */
    uint32_t version;               /* the SDP's o= version: 1, +1 per change */
    bool announce_now;              /* changed (or new): announce with the next cycle */
    uint8_t deletes;                /* SAP deletions still to send after it ended */
    uint32_t live_ms;               /* the last live cue (a live session ends NP_CAPTION_LIVE_SHOW_MAX_MS later) */
    uint8_t live_sends;             /* the live cue being sent: sends left */
    uint32_t live_next_ms;
    uint16_t live_len;
    uint8_t live_msg[NP_CAPTION_LIVE_MAX_LEN];
} mcast_cc_session_t;

/* The player's position report (control API): film position X at USB position N of card stream E. */
typedef struct {
    uint32_t film;                  /* not 0 while a film plays; 0 = stopped */
    uint32_t position_ms;           /* X: the media time of the sample at N */
    uint8_t state;                  /* np_caption_state_t */
    uint8_t reason;                 /* np_caption_reason_t: why the player sent it (tick = the periodic one) */
    uint32_t rate;                  /* 16.16, 0 = normal speed */
    uint32_t epoch;                 /* the laptop's card stream (ADR-0023), 0 = no USB position */
    uint64_t usb_pos;               /* N */
} mcast_cc_report_t;

typedef struct {
    mcast_cc_session_t s[MCAST_CC_SESSIONS];
    uint8_t turn;                   /* the session whose piece comes next */
    uint32_t credit;                /* the carousel's pieces earned, x MCAST_CC_CREDIT */
    uint32_t live_id;               /* the last live cue's id */
    /* the timeline */
    bool have;                      /* a report was taken */
    mcast_cc_report_t rep;          /* the latest, with its reason as sent */
    uint32_t idx;                   /* the tap index of its USB position (or of its arrival: approx) */
    bool approx;
    uint32_t seq;
    uint32_t rep_ms;                /* when it came */
    bool stale;                     /* sent with NP_CAPTION_FLAG_STALE */
    uint32_t next_ms;               /* the next periodic send */
    uint8_t sends;                  /* event sends left (the next at repeat_ms) */
    uint32_t repeat_ms;
} mcast_cc_t;

/** Set up: no session, no report; the timeline's sequence numbers start after seq0 (random per boot). */
void mcast_cc_init(mcast_cc_t *c, uint32_t seq0);

/** The label announced (s=): `in` cleaned as a title (np_title_clean) and cut to NP_CAPTION_LABEL_MAX bytes at a
 *  character; nothing left: "<LANG> subtitles" / "<LANG> SDH" / "<LANG> live" (the language in capitals). */
void mcast_cc_label(const char *in, uint8_t kind, const char *lang, char out[NP_CAPTION_LABEL_MAX + 1]);

/** Session `session` (1..8) gets the list (len bytes, the caller's buffer, kept until handed back). Checked with
 *  np_caption_list_check (*info: its fields, or the error and offset). The same list again: only the label (version
 *  + 1 if it changed); another list: the carousel starts at piece 0, version + 1, announced at once. Returns 0,
 *  NP_ERR_INVALID (session) or NP_ERR_MALFORMED (the list; nothing changed). *old: a buffer no longer used (free it),
 *  or NULL. */
int mcast_cc_set(mcast_cc_t *c, uint8_t session, const char *label, const uint8_t *list, size_t len,
                 np_caption_list_t *info, const uint8_t **old);

/** End session `session`: MCAST_CC_DELETES SAP deletions follow, nothing else is sent. *old: its list, or NULL. */
void mcast_cc_end(mcast_cc_t *c, uint8_t session, const uint8_t **old);

/** A live cue (cue->kind and text; start/end unused) for language `lang` (ISO 639-3): to the session of that
 *  language (a list's, or a live session), else a new live session in the first free slot with `label` (or the
 *  default). clear: remove the live cue (no text). Built at once, sent 3 times NP_CAPTION_REPEAT_MS apart from now.
 *  Returns the session (1..8), 0 when every slot is taken, NP_ERR_INVALID for a language or text the rules refuse. */
int mcast_cc_live(mcast_cc_t *c, const char *lang, const char *label, const np_caption_cue_t *cue, uint32_t show_ms,
                  bool clear, uint32_t now_ms);

/** A live send due at now_ms: the session (1..8) and its message (*msg, *len), or 0. Call until 0. */
uint8_t mcast_cc_live_due(mcast_cc_t *c, uint32_t now_ms, const uint8_t **msg, size_t *len);

/** Live sessions with no live cue for NP_CAPTION_LIVE_SHOW_MAX_MS end. Returns the bits of the sessions that ended. */
uint8_t mcast_cc_tick(mcast_cc_t *c, uint32_t now_ms);

/** Bit s-1: session s is announced (np_direct_hub_t.cc_mask). */
uint8_t mcast_cc_mask(const mcast_cc_t *c);

/** Session s's SDP (np_caption_sdp_build) from origin, with the default group of s and the direct port (0 = none). */
int mcast_cc_sdp(const mcast_cc_t *c, uint8_t session, uint32_t origin, uint16_t direct_port, char *out, size_t cap);

/** Should session s's SAP go out now? tick = the periodic SAP time. An announced session: at a tick, or at once after
 *  a change (*is_delete false); an ended one: its remaining deletions, one per call at once and then at the ticks
 *  (*is_delete true). */
bool mcast_cc_sap(mcast_cc_t *c, uint8_t session, bool tick, bool *is_delete);

/** The carousel: pieces earned over elapsed_us at per_s pieces per second (at most MCAST_CC_BURST at once). */
unsigned mcast_cc_pieces_due(mcast_cc_t *c, uint32_t elapsed_us, unsigned per_s);

/** The next piece of the carousel (the sessions with a list in turn, each in order, looping): *m (data points into
 *  the list) and its session; false without a list. */
bool mcast_cc_next_piece(mcast_cc_t *c, np_caption_msg_t *m);

/** Piece `index` (taken modulo the pieces) of session s, for a direct copy's own round; false without a list. */
bool mcast_cc_piece(const mcast_cc_t *c, uint8_t session, uint16_t index, np_caption_msg_t *m);

/** The cycles between two pieces to one copy: 50 / per_copy_s, or more when `wanting` copies ask for pieces and
 *  all_s pieces a second are shared by all of them (every copy then waits its turn: no copy is starved). */
uint32_t mcast_cc_push_interval(unsigned wanting, unsigned per_copy_s, unsigned all_s);

/** May a copy asking for pieces get one in this cycle? At most one per `interval` cycles per copy (*last: its last
 *  cycle, 0 = never), and while *budget lasts (taken). */
bool mcast_cc_push_ok(uint32_t *last, uint32_t cycle, uint32_t interval, unsigned *budget);

/** A position report at now_ms, placed at tap index idx (approx: by its arrival). A report whose film or state differs
 *  from the last one is an event even when the player called it a tick (reason film / play / pause / stop); an event
 *  is sent at once and twice more NP_CAPTION_REPEAT_MS apart. Every report is a new timeline (seq + 1). */
void mcast_cc_report(mcast_cc_t *c, const mcast_cc_report_t *r, uint32_t idx, bool approx, uint32_t now_ms);

/** Is a timeline due at now_ms (an event's send, or the periodic one every NP_CAPTION_TIMELINE_MS)? Takes it. No
 *  report yet: never. More than NP_CAPTION_STALE_MS since the report: the stale flag (a new seq once). */
bool mcast_cc_timeline_due(mcast_cc_t *c, uint32_t now_ms);

/** The TIMELINE for session s: the streams in `sent` (bit i = stream i+1), each at R = idx + ts_off[i] + lookahead
 *  (the sound of position X at that stream's RTP timestamp); stopped: no streams. Returns the length or NP_ERR_*. */
int mcast_cc_timeline(const mcast_cc_t *c, uint8_t session, uint16_t sent, const uint32_t ts_off[NP_MAX_STREAMS],
                      uint32_t lookahead, uint8_t *out, size_t cap);

/** A short line for the log, e.g. "film 7 at 754.3 s playing (usb), seq 12". */
void mcast_cc_line(const mcast_cc_t *c, uint32_t now_ms, char *out, size_t cap);
