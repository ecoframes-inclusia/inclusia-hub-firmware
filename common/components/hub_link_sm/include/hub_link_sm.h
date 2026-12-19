/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_link_sm — the push state machine of one P4 -> S31 control link (fw-p4-hub hub_link), as pure
 * C with injected time, so every race it guards against is a host test (test/test_hub_link_sm.c).
 *
 * States: OFFLINE -> (link up) HANDSHAKE -> (HELLO_ACK, same protocol version) CONFIGURING -> READY.
 * A push sends, as acknowledged requests, one SET_BROADCAST per broadcast of the board, SET_INPUT,
 * SET_MODE, then START or STOP (as asked last). One request is in flight at a time.
 *
 * Rules (hub_link's owner, p4-link, keeps them; hub_link.h documents what callers see):
 *  - Pushes are numbered (profile_seq). A new profile restarts the push once the request in flight
 *    is answered; a push counts as applied (applied_seq) only when its last request is answered, and
 *    the caller builds every request of push N from profile N (it refuses to send a request whose
 *    push is stale), so applied_seq = N means the S31 got all of profile N.
 *  - The request in flight stays in flight until the session reports its ACK or its failure, also
 *    across a link drop (link_session retries it and then gives up on its own). Nothing else is sent
 *    meanwhile, so an ACK event always belongs to the request this machine waits for.
 *  - START/STOP follows on_air_seq: every hub_link_set_on_air() is sent once more, also one that
 *    arrives while the previous START/STOP is in flight.
 *  - Non-OK ACKs count in config_rejects (all) and in the push's rejects; the push still goes on.
 *  - A request that got no ACK at all (or could not be sent) is sent again after RETRY_MS.
 *  - Channel map (added 2026-10-24, SET_CHAN_MAP in docs/link-protocol.md): with chan_map_seq != 0
 *    every push starts with SET_CHAN_MAP (before the broadcasts, the mode and START), and a new map
 *    (chan_map_seq bumped) is sent alone once the S31 is READY. The caller always sends it with
 *    NEXT_START, so the S31 applies it when its broadcasts next start from idle (between films), never
 *    on air. A STATUS that reports another map in use, with none pending, makes it send the map again,
 *    at most CHAN_MAP_RESENDS times per map and link, CHAN_MAP_RECHECK_MS apart; only a STATUS newer
 *    than the map's ACK counts. An S31 that answers ACK 1 (unsupported, older firmware) gets no more
 *    maps until the next handshake; that is not a reject. chan_map_seq 0 = no channel map at all.
 *  - S31 restart while the link stays up (added 2026-10-26, bench: an S31 back on air in 1.9 s, faster
 *    than the link timeout, kept its built-in names until the hub rebooted): the machine handshakes
 *    and pushes the whole profile again, as after a link down/up, when
 *      a) the S31's boot event (fw-s31-tx EVENT 0x8100) arrives, except the one it sends at its own link
 *         up: after every link up (and after a restart found by b) one boot event is expected within
 *         BOOT_EVENT_GRACE_MS and only noted; or
 *      b) a STATUS reports a smaller uptime_ms than the STATUS before it on this link (the 32-bit wrap
 *         after 49.7 days excepted). The first STATUS after a link up or a restart only sets the base,
 *         so one reboot never counts twice.
 *    s31_restarts counts them. A request in flight stays in flight, as at a link drop.
 *  - fw-s31-tx EVENT 0x8103 (a Bluetooth controller assert caused its last reset; value = assert id)
 *    is counted in bt_asserts; it is the S31's report, not a link error, and changes nothing else.
 *  - TDM clock pause (added 2026-10-27, p4-audio's audio_hub_tdm_pause(); bench: an S31 that started
 *    into a running TDM clock may air its four languages rotated, and realigns in every clock gap): one
 *    pause is due once the push after an S31 (re)start is applied. The (re)starts are:
 *      a) each restart found while the link stays up (boot event or uptime, above);
 *      b) a restart while the link was down (changed 2026-10-28 evening): a reset longer than the link
 *         timeout (a flash, a power cycle, an unplugged cable) shows only as a link down/up whose boot
 *         event counts as the expected one. The first STATUS after the link up decides: the S31 booted
 *         while the link was down when its boot moment on the hub's clock (now_ms - uptime_ms) is more
 *         than DOWN_RESTART_MARGIN_MS later than the one of its last STATUS (or of the restart found
 *         last: the moment it was found). With no STATUS since the hub's start (now_ms counts from it),
 *         an S31 that booted after the hub (or with it, within the margin) counts as one, so an S31 powered
 *         up after the hub gets its pause. restarts_while_down counts them; hub_link_sm_status()
 *         returns HUB_LINK_SM_RESTART_WHILE_DOWN (no new handshake: the link up's push is the full push).
 *         A link blip of a running S31 gives NO pause (bench 2026-10-28 evening: the pause after every
 *         link up cut its broadcasts ~100 ms mid-film; the slot tags keep the order over such a blip).
 *         An S31 that sends no STATUS after the link up gets none.
 *    The pause comes after that push is applied, or at once when the deciding STATUS comes later.
 *    hub_link_sm_take_tdm_pause() returns true once for it. A new profile, START/STOP or a channel map
 *    gives none. (Re)starts before that push is applied share one pause (the S31 only needs a gap after
 *    its last start); a link drop in between keeps it due for the push after the next link up.
 *    tdm_pauses counts them.
 *
 * The caller (one task) feeds events as they arrive, then calls hub_link_sm_poll() and performs the
 * action it returns.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_LINK_SM_HELLO_PERIOD_MS 500
#define HUB_LINK_SM_RETRY_MS        1000
#define HUB_LINK_SM_CHAN_MAP_RECHECK_MS 5000 /* added 2026-10-24 */
#define HUB_LINK_SM_CHAN_MAP_RESENDS    3
#define HUB_LINK_SM_BOOT_EVENT_GRACE_MS 5000 /* added 2026-10-26 */
#define HUB_LINK_SM_DOWN_RESTART_MARGIN_MS 1000 /* added 2026-10-28 (STATUS comes at 1 Hz) */

/* fw-s31-tx's own EVENT codes (tx_events.h; private range 0x8000+ of docs/link-protocol.md) the hub
 * acts on. Added 2026-10-26. */
#define HUB_LINK_SM_EVT_S31_BOOT      0x8100u /* value 0; sent once at every S31-side link up */
#define HUB_LINK_SM_EVT_S31_BT_ASSERT 0x8103u /* value = controller assert id; sent with the boot event */

/** Why hub_link_sm_status() / hub_link_sm_event() restarted the handshake (added 2026-10-26). */
typedef enum {
    HUB_LINK_SM_RESTART_NONE = 0,
    HUB_LINK_SM_RESTART_BOOT_EVENT, /* the S31's boot event, not the one expected at link up */
    HUB_LINK_SM_RESTART_UPTIME,     /* its STATUS uptime went backwards */
    HUB_LINK_SM_RESTART_WHILE_DOWN, /* its first STATUS after a link up: it booted while the link was down
                                       (added 2026-10-28; no new handshake, only the TDM clock pause) */
} hub_link_sm_restart_t;

/* Same order and values as hub_s31_state_t (hub_link.h asserts it). */
typedef enum {
    HUB_LINK_SM_OFFLINE = 0,
    HUB_LINK_SM_HANDSHAKE,
    HUB_LINK_SM_CONFIGURING,
    HUB_LINK_SM_READY,
} hub_link_sm_state_t;

/* Same order and values as hub_link_push_t (hub_link.h asserts it). */
typedef enum {
    HUB_LINK_SM_PUSH_WAITING = 0,
    HUB_LINK_SM_PUSH_SENDING,
    HUB_LINK_SM_PUSH_DONE,
    HUB_LINK_SM_PUSH_REJECTED,
} hub_link_sm_push_t;

typedef enum {
    HUB_LINK_SM_SEND_NONE = 0,
    HUB_LINK_SM_SEND_HELLO,     /* unacknowledged */
    HUB_LINK_SM_SEND_BROADCAST, /* SET_BROADCAST for profile broadcast .bcast */
    HUB_LINK_SM_SEND_INPUT,     /* SET_INPUT */
    HUB_LINK_SM_SEND_MODE,      /* SET_MODE */
    HUB_LINK_SM_SEND_START,
    HUB_LINK_SM_SEND_STOP,
    HUB_LINK_SM_SEND_CHAN_MAP, /* SET_CHAN_MAP with NEXT_START (added 2026-10-24) */
} hub_link_sm_send_t;

typedef enum {
    HUB_LINK_SM_STEP_BROADCASTS = 0,
    HUB_LINK_SM_STEP_INPUT,
    HUB_LINK_SM_STEP_MODE,
    HUB_LINK_SM_STEP_START,
    HUB_LINK_SM_STEP_CHAN_MAP, /* first step of a push when there is a map (added 2026-10-24) */
} hub_link_sm_step_t;

/** What the caller sends now. For BROADCAST and MODE, build it from profile `seq` or not at all. */
typedef struct {
    hub_link_sm_send_t what;
    int bcast;    /* profile broadcast index (BROADCAST only), else -1 */
    uint32_t seq; /* push this request belongs to */
} hub_link_sm_action_t;

/** What the caller knows at poll time (the profile fields read together, under the profile's lock). */
typedef struct {
    int64_t now_ms;
    uint32_t profile_seq; /* latest profile push */
    uint32_t bcast_mask;  /* this board's broadcasts in that profile: bit i = profile broadcast i */
    uint32_t on_air_seq;  /* bumped by every START/STOP request of the operator */
    bool want_on_air;     /* the last one: START (true) or STOP */
    bool busy;            /* the session still has an acknowledged request pending */
    /* channel map (added 2026-10-24) */
    uint32_t chan_map_seq;    /* the hub's map: bumped by every new one; 0 = no channel map (none sent) */
    uint32_t status_seq;      /* STATUS messages received on this link so far */
    bool status_map_differs;  /* the latest STATUS reports a map in use, other than map chan_map_seq,
                                 and none pending */
} hub_link_sm_input_t;

typedef struct {
    hub_link_sm_state_t state;
    bool link_up;
    bool version_mismatch;

    /* push in progress (or the last one) */
    uint32_t push_seq;
    bool push_active;       /* a profile push is running (false: READY, or a START/STOP-only resend) */
    bool restart;           /* start a push at the next poll (after a handshake) */
    hub_link_sm_step_t step;
    uint32_t bcast_left;    /* broadcasts of this push not sent yet */
    uint32_t push_rejects;
    int64_t next_try_ms;

    /* the request in flight */
    bool awaiting;
    hub_link_sm_action_t inflight;
    bool inflight_in_push;
    uint32_t inflight_on_air_seq;

    uint32_t on_air_done_seq; /* last START/STOP request the S31 answered */

    /* published through hub_s31_info_t */
    uint32_t applied_seq;
    uint32_t applied_rejects;
    uint32_t config_rejects;

    /* channel map (added 2026-10-24) */
    uint32_t chan_map_done_seq;   /* last map the S31 answered (any result) */
    bool chan_map_unsupported;    /* it answered ACK 1: no maps until the next handshake */
    uint32_t inflight_chan_map_seq;
    bool chan_map_answered;       /* set by the ACK; the next poll notes chan_map_status_seq */
    uint32_t chan_map_status_seq; /* status_seq when the last map was answered */
    uint32_t chan_map_resends;    /* resends of map chan_map_done_seq after a differing STATUS */
    int64_t chan_map_next_ms;     /* no resend before this */

    /* S31 restarts while the link stays up (added 2026-10-26) */
    bool boot_expected;          /* the boot event of the S31's own link up may still come */
    int64_t boot_expected_ms;    /* since when; -1 = from the next poll */
    bool uptime_known;           /* uptime_ms is the base for the next STATUS */
    uint32_t uptime_ms;          /* uptime_ms of the last STATUS on this link */
    uint32_t uptime_status_seq;  /* status_seq of that STATUS */
    uint32_t s31_restarts;       /* restarts found while the link stayed up */
    uint32_t bt_asserts;         /* EVENT 0x8103 received */

    /* TDM clock pause after an S31 (re)start (added 2026-10-27) */
    bool tdm_pause_armed;        /* a pause once the next push is applied */
    bool tdm_pause_due;          /* that push is applied: hub_link_sm_take_tdm_pause() returns true */
    uint32_t tdm_pauses;         /* pauses taken */

    /* restart while the link was down (added 2026-10-28) */
    bool up_check;               /* the next STATUS is the first after a link up: did the S31 restart? */
    bool push_applied_since_up;  /* the push after the last handshake is applied */
    bool base_known;             /* uptime_ms / uptime_at_ms hold a STATUS (or a restart) of this hub run */
    int64_t uptime_at_ms;        /* now_ms when uptime_ms was read (or the restart was found, uptime_ms 0) */
    uint32_t restarts_while_down; /* restarts found by the first STATUS after a link up */
} hub_link_sm_t;

void hub_link_sm_init(hub_link_sm_t *sm);

void hub_link_sm_link_up(hub_link_sm_t *sm);
void hub_link_sm_link_down(hub_link_sm_t *sm);
/** HELLO_ACK received; version_ok = same link protocol version on both sides. */
void hub_link_sm_hello_ack(hub_link_sm_t *sm, bool version_ok);
/** The session saw a HELLO/HELLO_ACK of another protocol version. */
void hub_link_sm_version_mismatch(hub_link_sm_t *sm);
/** The request in flight was answered: ok = LINK_ACK_OK. Ignored when nothing is in flight. */
void hub_link_sm_ack(hub_link_sm_t *sm, bool ok);
/**
 * The request in flight was answered with ACK 1 (unsupported). For SET_CHAN_MAP: an older S31, not an
 * error (the push goes on, no more maps until the next handshake); for any other request the same as
 * hub_link_sm_ack(sm, false). Added 2026-10-24.
 */
void hub_link_sm_ack_unsupported(hub_link_sm_t *sm);
/** The request in flight got no ACK after all retries: it is sent again after RETRY_MS. */
void hub_link_sm_ack_failed(hub_link_sm_t *sm, int64_t now_ms);

/**
 * A STATUS arrived: `status_seq` counts the STATUS messages of the link (a repeated seq is ignored),
 * `uptime_ms` is its uptime. Restarts the handshake when the uptime went backwards (rules above); the
 * first STATUS after a link up may return HUB_LINK_SM_RESTART_WHILE_DOWN (TDM clock pause only).
 * Feed it before hub_link_sm_event() of the same poll, with the poll's now_ms. Added 2026-10-26.
 */
hub_link_sm_restart_t hub_link_sm_status(hub_link_sm_t *sm, uint32_t status_seq, uint32_t uptime_ms, int64_t now_ms);
/**
 * An EVENT arrived with `code`: the boot event may restart the handshake, 0x8103 is counted, any other
 * code changes nothing. Added 2026-10-26.
 */
hub_link_sm_restart_t hub_link_sm_event(hub_link_sm_t *sm, uint16_t code, int64_t now_ms);

/** What to send now (HUB_LINK_SM_SEND_NONE: nothing). A returned request is in flight from now on. */
hub_link_sm_action_t hub_link_sm_poll(hub_link_sm_t *sm, const hub_link_sm_input_t *in);
/** The caller could not send the request poll() returned (or its push was stale): tried again later. */
void hub_link_sm_send_failed(hub_link_sm_t *sm, int64_t now_ms);
/**
 * True once per due TDM clock pause (rules above; the caller then calls audio_hub_tdm_pause() for this
 * board's bus), false otherwise. Call it after the ACKs of a poll were fed. Added 2026-10-27.
 */
bool hub_link_sm_take_tdm_pause(hub_link_sm_t *sm);

/** Next push number after `seq`: seq + 1, skipping 0 when it wraps. */
uint32_t hub_link_sm_next_seq(uint32_t seq);

/**
 * Where push `seq` stands: DONE/REJECTED once applied_seq reached it (wrap-safe; a newer push counts),
 * else SENDING when the link is past the handshake (linked = CONFIGURING or READY), else WAITING.
 * seq 0 is WAITING.
 */
hub_link_sm_push_t hub_link_sm_push_state(bool linked, uint32_t applied_seq, uint32_t applied_rejects, uint32_t seq);

const char *hub_link_sm_push_name(hub_link_sm_push_t s);
const char *hub_link_sm_send_name(hub_link_sm_send_t s);

/* What the S31 accepts in SET_BROADCAST (fw-s31-tx bcast.h BCAST_NAME_MAX / BCAST_PROGRAM_INFO_MAX; it
 * answers ACK 2 for a longer one and keeps its old name on air). The link struct is wider (33 / 64). */
#define HUB_LINK_SM_S31_NAME_MAX         32
#define HUB_LINK_SM_S31_PROGRAM_INFO_MAX 40

/**
 * Copies `src` to `dst` (capacity `cap`, always NUL-terminated) cut to at most `max_bytes` bytes and to
 * `cap - 1`, never inside a UTF-8 character: a character that does not fit whole is dropped whole.
 * Returns how many bytes of `src` were left out (0 = copied whole).
 */
size_t hub_link_sm_utf8_copy(char *dst, size_t cap, const char *src, size_t max_bytes);

#ifdef __cplusplus
}
#endif
