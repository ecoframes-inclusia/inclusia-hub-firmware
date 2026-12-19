/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Encoder-card streams of net_mcast (ADR-0035; docs/multicast.md "Encoder-card streams"): the pure part, host-tested
 * (test/test_mcast_encsrc.c). net_mcast.c keeps the block feed, the inbox, the timer, the RTP streams and the sending.
 *
 * The card (a second P4 behind hub_enc) encodes the streams it has sound for and hands back each stream's 20 ms Opus
 * frame with the tap position of its first sample. The sources at each moment are net_proto's np_encsrc_rule(): a plan
 * with the card adopted gives it every stream it has a feed for; when it goes (hub_enc says the link is down, or no
 * usable frame of any of its streams comes for the timeout) the hub takes its feeds back and the rest go to the laptop
 * or end; when it comes back during a film it takes only streams that are not on air. Only streams that sound count
 * for the timeout (mcast_enc_sound): the card sends nothing for a stream with nothing to encode, so while nothing plays
 * the card is judged by hub_enc's link alone, and a card lost by the timeout while it still says up is adopted again
 * while nothing plays (mcast_enc_retry, every MCAST_ENC_RETRY_MS). This module keeps the card's
 * state, each stream's source, health and counters, the tap times of the recent blocks (to place a frame) and checks
 * a frame. Placing uses mcast_laptop_due() and holding mcast_laptop_queue_t (mcast_laptop.h), as for laptop frames.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mcast_live.h"
#include "net_proto.h"

#define MCAST_ENC_STREAMS   MCAST_LIVE_STREAMS /* 16 */
#define MCAST_ENC_FRAME     960u               /* samples of a 20 ms frame */
#define MCAST_ENC_BLOCK     240u               /* frames of a 5 ms tap block */
#define MCAST_ENC_HIST      64u                /* tap blocks whose time is kept: 320 ms */
#define MCAST_ENC_LATE_WINDOW_MS 1000u         /* health "late" while a late frame came within this long */
#define MCAST_ENC_EARLY_US  250000             /* a frame due later than this after it came is dropped (as a laptop's) */
#define MCAST_ENC_PAYLOAD_MAX 512u             /* bytes of a frame the hub takes */
#define MCAST_ENC_LOG_CAP   200
#define MCAST_ENC_RETRY_MS  2000u              /* a card lost by the timeout, still up: adopted again this often while
                                                  nothing plays (mcast_enc_retry) */
#define MCAST_ENC_LOOK_GAP_MS 120u             /* (2026-10-26) the sender looked at the card's frames this much later than
                                                  the last time: its own stall, not counted against the card */
#define MCAST_ENC_HANDBACK_MS 1000u            /* (2026-10-26) a stream asked back from the hub gets no card frame
                                                  within this long: the hand-back fails, the hub keeps it */

_Static_assert(MCAST_ENC_STREAMS == NP_MAX_STREAMS, "one stream numbering");
_Static_assert(MCAST_ENC_HIST * MCAST_ENC_BLOCK * 1000u / 48u > 250000u, "the history covers the early limit");

typedef struct {
    uint8_t source;             /* np_laptop_source_t the rule gave: OFF, HUB, LAPTOP or ENCODER */
    uint8_t health;             /* np_laptop_health_t of a card stream (OK for the others) */
    bool had;                   /* a usable card frame since its card role began */
    uint32_t since_ms;          /* its card role began */
    uint32_t last_ok_ms;        /* the last usable card frame */
    bool late_seen;
    uint32_t last_late_ms;
    bool unmapped;              /* the last card frame could not be placed */
    uint32_t sound_ms;          /* it began to sound (mcast_enc_sound) */
    uint32_t packets, late, dropped, restarts; /* card frames since the start: queued, dropped late, dropped otherwise,
                                                  with RESTART */
} mcast_enc_stream_t;

typedef struct {
    bool registered;            /* hub_enc registered */
    bool up;                    /* hub_enc's last link report */
    bool adopted;               /* the card counts as there: up and not timed out */
    bool stalled;               /* lost by the timeout while up: adopted again only after a report down, a new
                                   boot_id, or by mcast_enc_retry while nothing plays */
    uint8_t state;              /* the card's own state (0 boot, 1 running, 2 overload) */
    uint16_t boot_id;
    uint16_t timeout_ms;
    uint16_t card;              /* bit i: stream i+1 from the card now */
    uint16_t ended;             /* bit i: stream i+1 in the plan but sent by nobody (its announcement ended) */
    uint32_t last_ok_ms;        /* the last usable frame of any card stream (or the adoption) */
    uint16_t sound;             /* bit i: stream i+1 sounds now (mcast_enc_sound): only these count for the timeout */
    uint32_t awake_ms;          /* the card's streams began to sound (none sounded before): the timeout counts anew */
    uint32_t adoptions, losses, restarts_seen, retries;
    uint32_t last_change_ms;
    /* The hub's own stalls (2026-10-26, bench-47): time in which the sender could not take the card's frames does not
     * count for the timeout (mcast_enc_look, mcast_enc_excuse). */
    bool looked;                /* the sender looked at least once */
    uint32_t looked_ms;         /* ... last */
    bool excused;               /* the timeout counts from excused_ms at the earliest */
    uint32_t excused_ms;
    uint32_t excuses;           /* stalls excused since the start (the log) */
    /* The adoption's grace (2026-10-26, bench-b2): the timeout of every card stream and of the card counts from the
     * last adoption (link, retry) at the earliest; a reference later than the clock asked counts as now. */
    uint32_t adopted_ms;
    /* The hand-back (2026-10-26, bench-b2; docs/multicast.md "The hand-back"): the streams the hub took back in a
     * fallback return to the card when it is back mid-film, each from the card's first frame placed on time. */
    uint16_t fb_taken;          /* bit i: stream i+1 taken back from the card by the hub's fallback, still the hub's */
    uint16_t handing;           /* bit i: ... asked of the card again while the hub still sends it */
    uint32_t handing_ms;        /* the last hand-back began */
    uint32_t handbacks;         /* streams handed back to the card since the start */
    uint32_t handback_fails;    /* ... that got no frame within MCAST_ENC_HANDBACK_MS (they stay the hub's) */
    mcast_enc_stream_t s[MCAST_ENC_STREAMS];
} mcast_enc_t;

void mcast_enc_init(mcast_enc_t *e, uint16_t timeout_ms);

/** The rule's result for a moment at now_ms: each stream's source, the card and ended masks; a stream that becomes a
 *  card stream starts waiting for its frames afresh. Counts an adoption when the card gets streams it had not. */
void mcast_enc_apply(mcast_enc_t *e, const np_encsrc_t *r, uint32_t now_ms);

/** The rule's inputs from net_mcast's view: sent, the feeds, K, the laptop; now[] from each stream's source (laptop
 *  streams as laptop_quiet says: NONE for a quiet one), the card adopted, the moment. */
void mcast_enc_rule_in(const mcast_enc_t *e, uint16_t sent, uint16_t hub_feeds, uint16_t enc_feeds, uint8_t k,
                       bool laptop_on, bool laptop_present, uint16_t laptop_quiet, uint8_t moment, np_encsrc_in_t *in);

typedef enum {
    MCAST_ENC_LINK_NONE = 0,    /* nothing to do */
    MCAST_ENC_LINK_ADOPT,       /* the card came: run the rule (PLAN while nothing plays, else BACK) */
    MCAST_ENC_LINK_LOSE,        /* the card went: run the rule (LOST) */
} mcast_enc_link_event_t;

/** hub_enc's link report at now_ms. A new boot_id while up is counted (restarts_seen), never a loss by itself. After
 *  a loss by the timeout (stalled) the card is adopted again only after a report down, with a new boot_id, or by
 *  mcast_enc_retry while nothing plays, so a card that says up and sends nothing does not come and go in a film. */
mcast_enc_link_event_t mcast_enc_link(mcast_enc_t *e, bool up, uint16_t boot_id, uint8_t state, uint32_t now_ms);

/** Unregistered (hub_enc stopped): a loss when it was adopted. */
mcast_enc_link_event_t mcast_enc_unregister(mcast_enc_t *e, uint32_t now_ms);

typedef enum {
    MCAST_ENC_FRAME_QUEUED = 0, /* placed and held until due */
    MCAST_ENC_FRAME_LATE,       /* came after its due time: dropped */
    MCAST_ENC_FRAME_UNMAPPED,   /* its position is not on the tap's history: dropped */
    MCAST_ENC_FRAME_DROPPED,    /* malformed, early, not after the last one, not a card stream now, inbox full */
} mcast_enc_frame_result_t;

/** A card frame of stream i at now_ms; restart = its RESTART flag. */
void mcast_enc_frame(mcast_enc_t *e, int i, mcast_enc_frame_result_t r, bool restart, uint32_t now_ms);

/** The streams that sound at now_ms: those the card is asked to encode while a stream plays (net_mcast: the block's
 *  active mask while audio_hub runs a USB stream, else 0). A stream that begins to sound gets the timeout afresh for its
 *  frames; when the card's first streams begin to sound, the card does too. Call before mcast_enc_tick. */
void mcast_enc_sound(mcast_enc_t *e, uint16_t sound, uint32_t now_ms);

/** Each card stream's health at now_ms (waiting, ok, late, missing, unmapped, overload; missing and unmapped only for a
 *  stream that sounds); true when the card counts as gone: adopted, card streams that sound, and no usable frame of any
 *  card stream for the timeout since the later of the last one, the moment they began to sound and the last adoption
 *  (the caller runs LOST). Nothing sounds: never gone by the timeout (hub_enc's link decides). A reference later than
 *  now_ms (stamped by a moment that read the clock after the caller did: bench-b2's false loss 82 ms after an
 *  adoption, 2026-10-26) counts as now, never as 49 days ago. */
bool mcast_enc_tick(mcast_enc_t *e, uint32_t now_ms);

/** The sender looks at the card's frames now (every pass, before it takes the inbox). A gap of more than
 *  MCAST_ENC_LOOK_GAP_MS since the last look is the hub's own stall (its sender behind, e.g. overloaded: bench-47,
 *  2026-10-26): the card's frames waited in the inbox or were dropped there, so the timeout counts anew from now. */
void mcast_enc_look(mcast_enc_t *e, uint32_t now_ms);

/** The hub dropped card frames itself (its inbox was full): the timeout counts anew from now_ms. */
void mcast_enc_excuse(mcast_enc_t *e, uint32_t now_ms);

/** Lost by the timeout while hub_enc still says up (stalled), and nothing plays (idle): adopted again
 *  MCAST_ENC_RETRY_MS after the loss or the last retry (MCAST_ENC_LINK_ADOPT: the caller runs PLAN), counted in
 *  retries. Never while something plays: a card lost during a film does not come and go in it. */
mcast_enc_link_event_t mcast_enc_retry(mcast_enc_t *e, bool idle, uint32_t now_ms);

/** The checks of a card frame before it is placed: stream 1..16, len 1..MCAST_ENC_PAYLOAD_MAX, one 20 ms mono Opus frame
 *  (np_opus_frame_samples 960), pos a multiple of 960. */
bool mcast_enc_frame_ok(uint8_t stream, const uint8_t *data, uint16_t len, uint64_t pos);

/** (2026-10-30, ADR-0036 S2) mcast_enc_frame_ok(), and with stereo_ok (the stream is announced stereo) also one 20 ms
 *  STEREO Opus frame (np_opus_frame_samples_ch(.., 2) 960). A stereo frame of a mono stream: false (dropped). */
bool mcast_enc_frame_ok_ch(uint8_t stream, const uint8_t *data, uint16_t len, uint64_t pos, bool stereo_ok);

/** "s1 encoder s2 encoder ... s9 ended" for the streams in sent (the card's health in brackets when not ok). */
void mcast_enc_line(const mcast_enc_t *e, uint16_t sent, char *out, size_t cap);

/** BACK only (2026-10-26): streams in the plan that are not on air (in off_air: the load governor's shed streams and
 *  the fallback's waiting ones) count as OFF, so the card takes them as idle roles. Other moments: nothing changes. */
void mcast_enc_rule_off_air(np_encsrc_in_t *in, uint16_t off_air);

/** The mask the card is asked to encode (the block's `active`): its streams that are on air (set up, not paused) and
 *  have a channel. */
uint16_t mcast_enc_asked(uint16_t card, uint16_t on_air, uint16_t has_channel);

/* ---- the hub's fallback after a loss during a film (2026-10-26, docs/multicast.md "The hub's fallback load") ---- */

typedef struct {
    uint16_t start;             /* taken back from the card and sent by the hub from the next frame */
    uint16_t wait;              /* taken back, not sent yet: back one at a time while the load allows (the governor) */
    uint16_t end;               /* taken back but beyond K: ended (the card takes it again when it comes back) */
} mcast_enc_fallback_t;

/** Of the streams the hub encodes after the rule (hub: those it kept and those it took back from the card, taken), in
 *  stream order (the broadcasts' phone copies 1..4 first, then phone streams 5..16): the first k (0 = no cap) stay,
 *  the streams it kept counting first; of the taken ones that stay, the first `first` start at once (255 = all) and
 *  the others wait; the taken ones beyond k end. */
void mcast_enc_fallback(uint16_t hub, uint16_t taken, uint8_t k, uint8_t first, mcast_enc_fallback_t *out);

/** The fallback's ended streams in the card's state: ended, source OFF (the next BACK gives them to the card). */
void mcast_enc_fallback_end(mcast_enc_t *e, uint16_t end);

/* ---- the hand-back when the card is back mid-film (2026-10-26, bench-b2; docs/multicast.md "The hand-back") ---- */

/** The streams the fallback took back from the card and the hub keeps (its start and wait): the hand-back's. A
 *  stream the card takes by the rule (apply) or that ends leaves the set. */
void mcast_enc_fallback_taken(mcast_enc_t *e, uint16_t taken);

/** At each moment of the rule, before it: a plan ends the fallback (nothing to hand back), a loss ends a hand-back
 *  under way (the hub keeps its streams; they stay the fallback's). */
void mcast_enc_handback_moment(mcast_enc_t *e, uint8_t moment);

/** BACK (the card adopted mid-film), after the rule: of the fallback's streams the hub sends now (hub_sent: on air,
 *  the hub's own encode) that the card has a channel for, those not yet asked are asked of the card (handing) while the
 *  hub goes on sending them; returns the streams asked now. */
uint16_t mcast_enc_handback_begin(mcast_enc_t *e, uint16_t hub_sent, uint16_t card_feeds, uint32_t now_ms);

/** The first card frame of handing stream i that will be sent on time (placed, its position after the hub's last
 *  frame): stream i becomes the card's from this frame (source ENCODER, its timeout from now), the hub stops. false
 *  when i is not handing. */
bool mcast_enc_handback_frame(mcast_enc_t *e, int i, uint32_t now_ms);

/** The handing streams that got no usable frame within MCAST_ENC_HANDBACK_MS: no longer asked, the hub keeps them
 *  (the next BACK asks again); counted in handback_fails. Returns them. */
uint16_t mcast_enc_handback_expire(mcast_enc_t *e, uint32_t now_ms);

/* ---- one presentation time for every stream (ADR-0015 with ADR-0035) ---- */

/** The send offset every stream keeps: the hub's nominal one plus the card's budget (0 before hub_enc registered). The
 *  budget stays for the whole boot, so a card stream, the hub's fallback for it and a laptop stream all keep it. */
uint32_t mcast_enc_send_offset_us(uint32_t nominal_us, uint32_t card_budget_us);

/** P, the a=x-presentation of every SDP: T minus the send offset rounded to whole ms; 0 (not announced) for T 0 or T at
 *  or below the offset. One value for all streams, whoever sends them. */
uint16_t mcast_enc_presentation_ms(uint16_t t_ms, uint32_t send_offset_us);

/* ---- the tap times of the recent blocks (net_mcast.c writes them from the tap, under its own care) ---- */

typedef struct {
    uint32_t end[MCAST_ENC_HIST];  /* tap index after the block (its slot: end / 240 % 64) */
    uint32_t t_us[MCAST_ENC_HIST]; /* its tap time */
} mcast_enc_hist_t;

void mcast_enc_hist_init(mcast_enc_hist_t *h);
void mcast_enc_hist_put(mcast_enc_hist_t *h, uint32_t end, uint32_t t_us);
/** The tap time of the block ending at tap index end; false when it is not (or no longer) kept. */
bool mcast_enc_hist_get(const mcast_enc_hist_t *h, uint32_t end, uint32_t *t_us);
