/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Laptop-encoded streams of net_mcast (ADR-0023, plan B; docs/multicast.md "Laptop-encoded streams"): the pure part,
 * host-tested (test/test_mcast_laptop.c). net_mcast.c keeps the socket, the timer, the RTP streams and the sending.
 *
 * The source rule (2026-10-06: the hub encodes first): of the streams sent, in stream order (broadcasts 1..4
 * by number, then the phone-only streams 5..16), the first K that the hub has a feed for (streams 1..8, the 8-wide
 * stream tap) are encoded by the hub itself, whatever the laptop sends; every other stream comes from the laptop
 * (streams 9..16 always, ADR-0025). Without the laptop's packets those streams are quiet (announced,
 * no audio) and say so in the status; the hub's own K streams are never touched by the laptop's state. Sources move
 * only when the plan is made again (the start, and a profile that changes which streams are sent, or K: between films,
 * U16) or when something failed: a laptop stream with no usable packets for the timeout goes quiet; on an overloaded
 * hub encoder the highest hub stream the laptop already sends in standby is handed to the laptop (only with the
 * laptop's NP_LAPTOP_FLAG_STANDBY), else the hub raises an alarm; a handed stream whose laptop packets stop comes back
 * to the hub's encoder.
 *
 * Placing a laptop frame (P unchanged, ADR-0015): the laptop stamps each frame with the USB position of its first
 * input sample. audio_hub tells, for each 5 ms block of the stream tap, the USB position it carries (AUDIO_HUB_BLOCK_POS);
 * the map turns a position into the hub's tap index and tap time, with the rate measured from the
 * tap's own stamps (the rate the USB feedback holds the laptop to). The hub sends a laptop frame at the time that
 * makes its send offset exactly NET_MCAST_SEND_OFFSET_US, the O of the hub's own frames, so the one announced P = T - O
 * holds for every stream whatever its source, and a source change moves no receiver's anchor.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mcast_live.h"
#include "net_proto.h"

#define MCAST_LAPTOP_STREAMS     MCAST_LIVE_STREAMS /* 16 (8 until 2026-10-07) */
#define MCAST_LAPTOP_FRAME       960u               /* samples of a 20 ms frame */
#define MCAST_LAPTOP_EARLY_US    250000             /* a frame due later than this after it arrives is dropped (early) */
#define MCAST_LAPTOP_LATE_US     40000              /* ... one due longer ago than this is dropped (late); less: sent at once */
#define MCAST_LAPTOP_QUEUE       16                 /* frames held per stream (320 ms > MCAST_LAPTOP_EARLY_US) */
#define MCAST_LAPTOP_OVER_WINDOW 50u                /* cycles (1 s) of the overload check */
#define MCAST_LAPTOP_OVER_TRIP   3u                 /* cycles over 20 ms in a window that make an overload */
#define MCAST_LAPTOP_MARGIN_PCT  75u                /* capacity: the hub's encoders may fill this much of a cycle */
#define MCAST_LAPTOP_RATE_MIN_US 200000u            /* the rate is measured over at least this long */
#define MCAST_LAPTOP_LOG_CAP     160
#define MCAST_LAPTOP_PAYLOAD_MAX 512                /* bytes of a frame the hub takes (net_mcast PKT_CAP: 204 kbit/s) */

_Static_assert(MCAST_LAPTOP_STREAMS <= NP_LAPTOP_MAX_STREAMS, "every stream has a number on the wire");
_Static_assert(MCAST_LAPTOP_QUEUE * 20000 > MCAST_LAPTOP_EARLY_US, "the queue holds every frame not dropped as early");

typedef enum {
    MCAST_LAPTOP_ROLE_OFF = 0,  /* not sent */
    MCAST_LAPTOP_ROLE_HUB,      /* one of the first K: the hub encodes it */
    MCAST_LAPTOP_ROLE_LAPTOP,   /* after the first K: the laptop's packets, quiet without them */
    MCAST_LAPTOP_ROLE_HANDED,   /* a hub stream handed to the laptop on overload (until the next plan or a failure) */
} mcast_laptop_role_t;

typedef struct {
    uint8_t role;               /* mcast_laptop_role_t */
    uint8_t source;             /* np_laptop_source_t, as the status says */
    uint8_t health;             /* np_laptop_health_t */
    bool had;                   /* a usable packet since the role began */
    uint32_t last_ok_ms;        /* the last usable packet (on time or late but sent) */
    uint32_t last_late_ms;      /* the last late one */
    bool late_seen;
    bool unmapped;              /* the last packet could not be placed */
    uint32_t packets, late, dropped; /* counters since start: sent, of them late, dropped */
} mcast_laptop_stream_t;

typedef struct {
    bool on;                    /* the laptop input is on */
    bool standby_ok;            /* the hub takes hand-offs (CONFIG_HUB_MCAST_LAPTOP_STANDBY) */
    uint8_t k;                  /* the hub encodes the first k streams sent that it has a feed for */
    uint16_t feeds;             /* bit i: the hub has sound for stream i+1 (MCAST_LIVE_FEED_MASK by init) */
    uint16_t timeout_ms;
    mcast_laptop_stream_t s[MCAST_LAPTOP_STREAMS];
    /* the laptop */
    bool present;               /* an authentic message within NP_LAPTOP_GONE_MS */
    uint32_t last_msg_ms;
    bool bye;                   /* it said BYE (until its next HELLO or AUDIO) */
    bool standby;               /* its last HELLO's NP_LAPTOP_FLAG_STANDBY */
    uint32_t streams;           /* its last HELLO's streams */
    uint32_t epoch;             /* its last HELLO's or AUDIO's epoch */
    uint16_t lookahead;
    char name[NP_LAPTOP_NAME_MAX + 1];
    /* overload */
    uint32_t cycles, over;      /* this window */
    bool alarm;                 /* the last window was overloaded and nothing could be handed over */
    uint32_t last_handoff_ms;
    bool handed_once;
    uint32_t handoffs;
    uint8_t capacity;           /* streams the hub could encode now with margin, 0 = not measured */
} mcast_laptop_t;

/** Set up: input on or off, the hub takes hand-offs or not, K (1..MCAST_LAPTOP_STREAMS; 0 = all), the timeout in ms;
 *  feeds = MCAST_LIVE_FEED_MASK (streams 1..8). */
void mcast_laptop_init(mcast_laptop_t *l, bool on, bool standby_ok, uint8_t k, uint16_t timeout_ms);

/** The source rule: of the streams sent (bit i = stream i+1 is sent: set up, enabled, not paused), in stream order, the
 *  first k (0 = all) that the hub has a feed for (feeds) are the hub's, every other one the laptop's; with the input
 *  off, none the laptop's. Returns the laptop's streams as bits. */
uint16_t mcast_laptop_rule_feeds(uint16_t sent, uint16_t feeds, uint8_t k, bool on);

/** mcast_laptop_rule_feeds() with the hub's feeds MCAST_LIVE_FEED_MASK. */
uint16_t mcast_laptop_rule(uint16_t sent, uint8_t k, bool on);

/** Make the plan again (the start, or a profile that may change the streams sent; with on / k as given now): each
 *  stream's role from mcast_laptop_rule_feeds with l->feeds (a stream sent without a feed and with the input off: off);
 *  a handed stream goes back to the hub. A stream whose role changes starts waiting for its source's packets afresh.
 *  Returns the bits of the streams whose role changed. */
uint16_t mcast_laptop_plan(mcast_laptop_t *l, uint16_t sent, bool on, uint8_t k, uint32_t now_ms);

/** An authentic HELLO / BYE / AUDIO (its epoch, streams, flags, lookahead, name) at now_ms: the laptop is present. */
void mcast_laptop_heard(mcast_laptop_t *l, const np_laptop_msg_t *m, uint32_t now_ms);

/** Does the hub use stream i's laptop packets now (queue and send them)? Its role is laptop or handed. Standby packets
 *  of a hub stream only keep its health for a hand-off (mcast_laptop_frame with sent false). */
bool mcast_laptop_uses(const mcast_laptop_t *l, int i);

/** A laptop frame of stream i at now_ms: sent (on time, or late within MCAST_LAPTOP_LATE_US), late, or dropped
 *  (unmapped = the hub could not place it). */
void mcast_laptop_frame(mcast_laptop_t *l, int i, bool usable, bool late, bool unmapped, uint32_t now_ms);

/** The 20 ms cycle of the hub's encoders: over = it took longer than 20 ms. Once per window (1 s): an overloaded window
 *  hands the highest hub stream the laptop sends in standby to the laptop (one per window; only with standby_ok and the
 *  laptop's standby flag, and only a stream whose standby packets came within the timeout), else raises the alarm.
 *  Returns the stream index handed over, or -1. */
int mcast_laptop_cycle(mcast_laptop_t *l, bool over, uint32_t now_ms);

/** The hand-off itself, for the load governor (ADR-0028): the highest hub stream the laptop sends in standby is handed to
 *  the laptop now (the rules of mcast_laptop_cycle; the alarm cleared). Returns its index, or -1 (the alarm is the
 *  caller's then). */
int mcast_laptop_handoff(mcast_laptop_t *l, uint32_t now_ms);

/** Each stream's source and health at now_ms (the timeout, BYE, the laptop gone, late packets in the last second,
 *  the alarm); a handed stream whose laptop packets stopped goes back to the hub (failure). Returns the bits of the
 *  streams whose source changed (for the log). */
uint16_t mcast_laptop_tick(mcast_laptop_t *l, uint32_t now_ms);

/** The capacity: how many streams the hub could encode now, from its encoders' average time per cycle for n streams
 *  (n >= 1, avg_us > 0): MCAST_LAPTOP_MARGIN_PCT of the 20 ms cycle over the time per stream, at most
 *  MCAST_LIVE_FEEDS (the streams it has sound for); 0 when not measured. */
uint8_t mcast_laptop_capacity(uint32_t enc_us_avg, uint8_t n);

/** The STATUS answer to a HELLO (or BYE) with epoch: code, K, offset O, want (laptop / handed streams), standby (hub
 *  streams, when the hub takes hand-offs), timeout, streams the hub can send, capacity, source and health per stream. */
void mcast_laptop_status(const mcast_laptop_t *l, uint8_t code, uint32_t epoch, uint32_t offset_us,
                         np_laptop_msg_t *out);

/** A short line of the sources for the log, e.g. "s1 hub s2 hub s3 hub s4 hub s5 laptop s6 none(missing)". */
void mcast_laptop_line(const mcast_laptop_t *l, uint16_t active, char *out, size_t cap);

/* ---- placing laptop frames on the hub's clock ---- */

/* One 5 ms block of the stream tap as audio_hub describes it (AUDIO_HUB_BLOCK_POS): the USB stream it belongs to and
 * the USB position of its first frame read; read frames from the USB input first, then pad frames of silence (a dry
 * FIFO); skipped = frames trimmed (catch-up) inside it. */
typedef struct {
    bool running;               /* the block carries a USB stream's frames */
    uint32_t stream;            /* audio_hub's USB stream count: a new value = a new card stream */
    uint64_t pos;
    uint16_t read;
    uint16_t pad;
    uint16_t skipped;
} mcast_laptop_block_t;

typedef struct {
    bool valid;                 /* the newest block was a full block of a running stream */
    uint32_t stream;            /* its USB stream */
    uint64_t pos_end;           /* the USB position of the frame after the newest block ... */
    uint32_t idx_end;           /* ... which is this tap index (frames the tap has written) */
    uint32_t t_end_us;          /* the newest block's tap time */
    uint32_t rate_mhz;          /* tap frames per second x 1000, measured (48000000 until measured) */
    bool r_have;
    uint32_t r_idx, r_us;       /* the start of the rate measurement */
    /* the laptop's epoch on the USB stream */
    uint32_t epoch;             /* the epoch placed (0 = none) */
    uint32_t epoch_stream;      /* ... on this USB stream */
    bool bound;
    uint32_t rebinds;
} mcast_laptop_map_t;

void mcast_laptop_map_init(mcast_laptop_map_t *m);

/** A block of the tap: end_idx = tap index after it, n frames, its tap time, and what audio_hub says of it. */
void mcast_laptop_map_block(mcast_laptop_map_t *m, uint32_t end_idx, uint32_t n, uint32_t t_us,
                            const mcast_laptop_block_t *b);

/** The epoch of a message: a new epoch is placed on the USB stream running now (if one runs; else it waits for one);
 *  the same epoch stays on its stream, and is not placed any more once audio_hub runs another stream (the laptop's
 *  card stream ended: it must come with a new epoch). True when epoch is placed on the running stream. */
bool mcast_laptop_map_bind(mcast_laptop_map_t *m, uint32_t epoch);

/** The tap index of USB position pos of the bound epoch (*idx), and the time it passes the tap (*t_us). False when the
 *  epoch is not placed or no full block of its stream was seen. */
bool mcast_laptop_map_place(const mcast_laptop_map_t *m, uint64_t pos, uint32_t *idx, uint32_t *t_us);

/** When a laptop frame must leave so its send offset is the hub's nominal one: t_end_us = the tap time of the frame's
 *  end (place(pos + 960)), plus (the hub's lookahead - the laptop's) + send_wait + (USB target - FIFO level), the same
 *  parts as the hub's own measured offset (docs/multicast.md "The stats line"). */
uint32_t mcast_laptop_due(uint32_t t_end_us, uint32_t hub_lookahead_us, uint16_t lookahead_samples,
                          uint32_t send_wait_us, uint32_t usb_target_us, uint32_t fifo_us);

typedef enum {
    MCAST_LAPTOP_QUEUE_IT = 0,  /* on time: hold it until due */
    MCAST_LAPTOP_SEND_NOW,      /* late, within MCAST_LAPTOP_LATE_US: send at once */
    MCAST_LAPTOP_DROP_LATE,
    MCAST_LAPTOP_DROP_EARLY,
} mcast_laptop_verdict_t;

/** A frame due at due_us that arrived at now_us. *lead_us = due - now (negative = late). */
mcast_laptop_verdict_t mcast_laptop_verdict(uint32_t due_us, uint32_t now_us, int32_t *lead_us);

/* ---- the frames held per stream ---- */

typedef struct {
    uint32_t idx;               /* tap index of the frame's first sample */
    uint32_t due_us;
    uint16_t len;
    uint8_t data[MCAST_LAPTOP_PAYLOAD_MAX];
} mcast_laptop_frame_t;

typedef struct {
    mcast_laptop_frame_t f[MCAST_LAPTOP_QUEUE];
    uint8_t head, n;
    bool have_last;
    uint32_t last_idx;          /* the last frame queued or sent: older or equal ones are stale */
} mcast_laptop_queue_t;

void mcast_laptop_queue_init(mcast_laptop_queue_t *q);

/** Hold a frame (payload copied). False (dropped) when it is not after the last one (a repeat or out of order), longer
 *  than MCAST_LAPTOP_PAYLOAD_MAX, or the
 *  queue is full. */
bool mcast_laptop_queue_push(mcast_laptop_queue_t *q, uint32_t idx, uint32_t due_us, const uint8_t *data, uint16_t len);

/** The oldest frame due at now_us (due <= now), or NULL; mcast_laptop_queue_pop() removes it. */
const mcast_laptop_frame_t *mcast_laptop_queue_due(const mcast_laptop_queue_t *q, uint32_t now_us);
void mcast_laptop_queue_pop(mcast_laptop_queue_t *q);

/** The earliest due time held (false when empty). */
bool mcast_laptop_queue_next(const mcast_laptop_queue_t *q, uint32_t *due_us);
