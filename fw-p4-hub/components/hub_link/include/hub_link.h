/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_link — the P4 side of the two P4 <-> S31 control links (link_proto over UART, P4 = master).
 *
 * Per link: handshake (HELLO -> HELLO_ACK), then push the screening profile for that board
 * (SET_BROADCAST for each of its broadcasts, SET_INPUT = I2S, SET_MODE, START) as acknowledged
 * requests, then collect STATUS (1 Hz) and EVENT messages for the UI and the logs.
 * The settings live in one place — the P4's profile — and are re-sent after every reconnect
 * (study p.19). Losing a link never stops a broadcast: the S31 keeps its last settings (p.36).
 *
 * Profile pushes are numbered (added 2026-09-27, contract/hub-link-applied-seq, for status.apply in
 * docs/control-api.md). The profile given to hub_link_start() is push 1; every
 * hub_link_apply_profile() starts the next one and returns its number (0 is never a push). Per S31,
 * hub_s31_info_t.applied_seq is the last push that S31 finished: every request of it answered, all
 * built from that one profile. A push that a newer one replaces before it finishes is never
 * reported: applied_seq jumps to the newer one. hub_link_push_state() turns this into the four
 * states of status.apply: waiting, sending, done, rejected. The push logic is the pure
 * common/components/hub_link_sm (host-tested).
 *
 * Four broadcasts per board (added 2026-10-24, Option A, docs/show-profile.md "Four slots per board"):
 * every profile broadcast of a board is pushed, slot 0..3, with SET_BROADCAST.i2s_channel = its slot,
 * which is the TDM slot of the board's bus on a TDM build (audio_hub_bus_slots() 4) and the left/right
 * channel on the stereo I2S builds (slots 0..1 only: the hub refuses others with
 * show_profile_check_slots() before they get here). START/STOP name all four slots.
 *
 * Channel map (added 2026-10-24, SET_CHAN_MAP in docs/link-protocol.md): one map of the 37 LE data
 * channels for every S31, all 37 until hub_link_set_chan_map() gives another. It goes first in every
 * push (so at every link up, before START) and alone when it changes, always with NEXT_START: an S31
 * applies it when its broadcasts next start from idle (between films), never on air. A STATUS that shows
 * another map in use with none pending gets it sent again (a few times). An S31 that answers ACK 1
 * (older firmware) is not counted as a reject. hub_s31_info_t.chan_map_state says where each S31 is;
 * the map in use, its HCI status and the level figures per slot are in status (link_status_t).
 *
 * Threads: hub_link_apply_profile(), hub_link_set_on_air(), hub_link_set_chan_map() and hub_link_get()
 * may be called from any task once hub_link_start() has returned; they hold hub_link's own locks only
 * briefly and never call back into the caller.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/uart.h"
#include "esp_err.h"
#include "link_proto.h"
#include "show_profile.h"

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_LINKS 2 /* link 0 = board A (S31 #1), link 1 = board B (S31 #2) */

typedef enum {
    HUB_S31_OFFLINE = 0,
    HUB_S31_HANDSHAKE,
    HUB_S31_CONFIGURING,
    HUB_S31_READY,
} hub_s31_state_t;

typedef struct {
    uart_port_t port;
    int tx_gpio;
    int rx_gpio;
} hub_link_pins_t;

typedef struct {
    hub_s31_state_t state;
    bool link_up;
    bool version_mismatch;
    bool have_info;
    link_hello_ack_t info;
    bool have_status;
    link_status_t status;
    uint32_t status_age_ms;
    uint32_t link_downs;
    uint32_t retransmits;
    uint32_t config_rejects;   /* requests the S31 answered with a non-OK ACK */
    char last_event[LINK_EVENT_TEXT_LEN];
    /* Added 2026-09-27 (contract/hub-link-applied-seq). */
    uint32_t applied_seq;      /* last profile push this S31 finished (see above); 0 = none since boot.
                                  Kept over a link drop: the S31 keeps its settings, and the hub re-sends
                                  the profile after the reconnect anyway */
    uint32_t applied_rejects;  /* non-OK ACKs within push applied_seq: 0 = the S31 took every setting */
    /* Added 2026-10-24 (link chain additions). The S31's own figures are in status: chan_map (in use),
       chan_map_flags, chan_map_hci, level_window_ms, health_count and health[] (per broadcast slot: the
       input that feeds it, its lock state, RMS/peak in 0.1 dBFS, silent/zero/clipped/not-fed flags,
       clips); all zero from an S31 firmware before 2026-10-24. */
    uint8_t chan_map_wanted[LINK_CHAN_MAP_LEN]; /* the hub's map (the same for every S31) */
    uint8_t chan_map_state;    /* hub_link_chan_map_t */
    uint8_t last_event_level;  /* link_event_level_t of last_event */
    uint16_t last_event_code;  /* link_event_code_t; 0 = free text (or no event yet) */
    uint8_t last_event_slot_mask; /* broadcast slots concerned, bit n = slot n; 0 = the whole board */
    int32_t last_event_value;  /* the number that goes with the code (docs/link-protocol.md) */
    uint32_t last_event_age_ms;/* UINT32_MAX = no event since boot */
    uint32_t events_warn;      /* EVENTs at level warn since boot */
    uint32_t events_error;     /* EVENTs at level error since boot */
    link_rx_stats_t rx;        /* the link's frame decoder: frames received, CRC/COBS/length errors */
} hub_s31_info_t;

/** Where one S31 stands with the hub's channel map (hub_s31_info_t.chan_map_state). Added 2026-10-24. */
typedef enum {
    HUB_LINK_CHAN_MAP_UNKNOWN = 0, /* no STATUS reports a map (offline, or firmware before 2026-10-24) */
    HUB_LINK_CHAN_MAP_IN_USE,      /* the S31 uses the hub's map */
    HUB_LINK_CHAN_MAP_PENDING,     /* it has a map waiting for its next start (between films) */
    HUB_LINK_CHAN_MAP_DIFFERENT,   /* it uses another map, none pending: being sent, or refused by its
                                      controller (status.chan_map_hci, EVENT CHAN_MAP_FAILED) */
    HUB_LINK_CHAN_MAP_UNSUPPORTED, /* it answered SET_CHAN_MAP with ACK 1 (older firmware) */
} hub_link_chan_map_t;

/** One S31's progress on one profile push (status.apply.boards[].state in docs/control-api.md). */
typedef enum {
    HUB_LINK_PUSH_WAITING = 0, /* no link or no handshake (version mismatch included): sent when it connects */
    HUB_LINK_PUSH_SENDING,     /* linked; this push, or a newer one, is being sent */
    HUB_LINK_PUSH_DONE,        /* finished, every setting accepted */
    HUB_LINK_PUSH_REJECTED,    /* finished, but the S31 refused at least one setting (its EVENT says which) */
} hub_link_push_t;

/** Boots both links and pushes `profile` (push 1) to each S31 as soon as it answers. */
esp_err_t hub_link_start(const hub_link_pins_t pins[HUB_LINKS], const show_profile_t *profile);

/**
 * Replace the profile and re-send it to both boards (a push already running is restarted after the
 * request in flight). The profile is copied. Returns the push number (2, 3, ...; wraps past 0), or 0
 * before hub_link_start() (nothing is sent).
 * Added 2026-09-27: the return value (it was void; callers that ignore it are unchanged).
 */
uint32_t hub_link_apply_profile(const show_profile_t *profile);

/**
 * The channel map for every S31 (bit i of byte i/8 = LE data channel i may be used, as SET_CHAN_MAP).
 * It must pass link_chan_map_valid() (at least 15 channels, none above 36), else false and nothing
 * changes; false also before hub_link_start(). The S31s apply it at their next start from idle (between
 * films), never on air. Until it is called the map is all 37 channels. Added 2026-10-24.
 */
bool hub_link_set_chan_map(const uint8_t map[LINK_CHAN_MAP_LEN]);

/** START or STOP both boards (operator action). Every call is sent, the last one wins. */
void hub_link_set_on_air(bool on_air);

void hub_link_get(int idx, hub_s31_info_t *out);

const char *hub_link_state_name(hub_s31_state_t s);

/**
 * Where push `seq` (a hub_link_apply_profile() result) stands on the S31 that `info` describes.
 * DONE or REJECTED also when a newer push has finished (its result is the one reported). seq 0 is
 * WAITING. Added 2026-09-27.
 */
hub_link_push_t hub_link_push_state(const hub_s31_info_t *info, uint32_t seq);

/** "waiting", "sending", "done", "rejected": the words of status.apply. Added 2026-09-27. */
const char *hub_link_push_name(hub_link_push_t s);

/** "unknown", "in_use", "pending", "different", "unsupported". Added 2026-10-24. */
const char *hub_link_chan_map_name(hub_link_chan_map_t s);

/**
 * A shared EVENT code's name ("input_lost", "big_restart", ... as in docs/link-protocol.md, lowercase),
 * "none" for 0, "private" for 0x8000..0xFFFF (one firmware's own), "unknown" otherwise. Added 2026-10-24.
 */
const char *hub_link_event_name(uint16_t code);

#ifdef __cplusplus
}
#endif
