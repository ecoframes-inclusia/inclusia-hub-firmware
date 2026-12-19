/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_enc_feed: the encoder card's block slots between the audio task, hub_enc's copier task and its link task
 * (docs/p4-enc.md section 10 "The feed"; pure C, host-tested in test/test_hub_enc_feed.c).
 *
 * The audio task (net_mcast's tap -> hub_enc_card.c block_cb) claims a slot, fills its header, marks it COPYING (the
 * copy is due) and wakes the copier task (CONFIG_HUB_ENC_FEED_TASK, core 1), which packs the block's samples into the
 * slot in wire format and makes it READY. Without the copier (variant enccpu) the audio task packs it itself and the
 * slot is READY at once. The link task takes the slots in order: READY = send, TORN = not clocked (the encoder fills
 * the gap), COPYING = wait for the copier.
 *
 * The tap's samples are valid only during the tap call (net_mcast.h): audio_hub packs the next block into the same
 * buffer one block later, after that block's input and router. A copy is therefore TORN when it ended more than
 * HUB_ENC_FEED_GUARD_US after the tap call, or when the next block's tap call came first; its slot is reused only
 * after the copier has finished with it (inflight).
 *
 * Every counter is a 32-bit atomic that only grows (the reader takes differences); the slowest-block values are
 * swapped to 0 by the reader. Writers: the audio task (next_block, claim, copy_due, cpu_copied, publish, cb_time), the
 * copier task (copy_take, copy_done) and the link task (peek, backlog_skip, release).
 *
 * The slot count and the backlog limit (2026-10-28, docs/p4-enc.md section 10 "The feed"): the link task skips the
 * oldest block (not clocked) only while more than the limit are published and not released. Kconfig
 * HUB_ENC_FEED_SLOTS (default 4) and HUB_ENC_BACKLOG_BLOCKS (default 2, the rule until then); hub_enc_feed_init()
 * takes both, so the host tests run every slot count up to HUB_ENC_FEED_SLOTS_MAX.
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define HUB_ENC_FEED_SLOTS_MAX       16u
#define HUB_ENC_FEED_BACKLOG_DEFAULT 2u /* the backlog limit until 2026-10-28: blocks sent above it count as late */
#ifdef CONFIG_HUB_ENC_FEED_SLOTS
#define HUB_ENC_FEED_SLOTS CONFIG_HUB_ENC_FEED_SLOTS
#else
#define HUB_ENC_FEED_SLOTS 4u
#endif
#ifdef CONFIG_HUB_ENC_BACKLOG_BLOCKS
#define HUB_ENC_FEED_BACKLOG CONFIG_HUB_ENC_BACKLOG_BLOCKS
#else
#define HUB_ENC_FEED_BACKLOG HUB_ENC_FEED_BACKLOG_DEFAULT
#endif
/* A power of two (the block counters wrap at 2^32), and two slots above the limit: the audio task can publish a block
 * while the link task clocks one, so a burst one past the limit skips the oldest block, not the newest (full). */
#if HUB_ENC_FEED_SLOTS < 4 || HUB_ENC_FEED_SLOTS > HUB_ENC_FEED_SLOTS_MAX || \
    (HUB_ENC_FEED_SLOTS & (HUB_ENC_FEED_SLOTS - 1))
#error "HUB_ENC_FEED_SLOTS must be 4, 8 or 16"
#endif
#if HUB_ENC_FEED_BACKLOG < 2 || HUB_ENC_FEED_BACKLOG + 2 > HUB_ENC_FEED_SLOTS
#error "HUB_ENC_BACKLOG_BLOCKS must be at least 2 and at most HUB_ENC_FEED_SLOTS - 2"
#endif
/* The arrays: the configured slots in the firmware, every count on the host. */
#ifdef ESP_PLATFORM
#define HUB_ENC_FEED_CAP HUB_ENC_FEED_SLOTS
#else
#define HUB_ENC_FEED_CAP HUB_ENC_FEED_SLOTS_MAX
#endif
/* From the tap call to the copy's end. The next tap call is 5 ms later while the audio task keeps time; the next
 * block is packed into the tap's buffer before its own tap call, after its input and router. 4 ms keeps 1 ms of a
 * block for that; a copy still running at the next tap call is torn whatever the guard. (1 ms until 2026-10-26: the
 * DMA copies of the bench, 0.35 ms on average and up to 2 ms, were torn about 7 times a film minute.) */
#define HUB_ENC_FEED_GUARD_US 4000u

typedef enum {
    HUB_ENC_FEED_FREE = 0, /* released by the link task (or never used) */
    HUB_ENC_FEED_COPYING,  /* published, the copy is due or runs */
    HUB_ENC_FEED_READY,    /* published, the samples are in the slot */
    HUB_ENC_FEED_TORN,     /* published, the samples may be mixed with the next block's: send as not clocked */
} hub_enc_feed_state_t;

typedef struct {
    unsigned n;                                /* slots (a power of two) */
    unsigned backlog;                          /* the backlog limit (hub_enc_feed_backlog_skip) */
    atomic_uint w, r;                          /* blocks published / released */
    atomic_uint c;                             /* blocks the copier has taken or passed */
    atomic_uint state[HUB_ENC_FEED_CAP];       /* hub_enc_feed_state_t */
    atomic_uint inflight[HUB_ENC_FEED_CAP];    /* the copier has not finished with the slot */
    atomic_uint tap_us[HUB_ENC_FEED_CAP];      /* esp_timer time of the slot's tap call (low 32 bits) */
    /* counters */
    atomic_uint full;        /* blocks not taken: every slot busy (or the block malformed: hub_enc_card) */
    atomic_uint copies_task; /* copies by the copier task that ended (in time or torn) */
    atomic_uint copies_cpu;  /* copies in the audio task (CONFIG_HUB_ENC_FEED_TASK off) */
    atomic_uint torn_next;   /* the next block's tap call came before the copy ended */
    atomic_uint torn_guard;  /* the copy ended (or would have started) after HUB_ENC_FEED_GUARD_US */
    atomic_uint copy_us_sum, copy_us_max; /* the copier's copies: tap call to the copy's end */
    atomic_uint cb_n, cb_sum16, cb_max;   /* the audio task's time in hub_enc's callback: CPU cycles (sum: / 16) */
} hub_enc_feed_t;

/* slots: 4, 8 or 16 and at most HUB_ENC_FEED_CAP, else HUB_ENC_FEED_SLOTS; backlog: 2 .. slots - 2, else the nearest
 * (hub_enc_card passes the Kconfig values). */
void hub_enc_feed_init(hub_enc_feed_t *f, unsigned slots, unsigned backlog);

/* Audio task, first thing at every tap call: a copy of the block before that has not ended is torn. */
void hub_enc_feed_next_block(hub_enc_feed_t *f);

/* Audio task: the slot for this block, or -1 (counted in full): all slots published and not released, or the next one
 * not yet finished with by the copier. */
int hub_enc_feed_claim(hub_enc_feed_t *f);

/* Audio task, slot i claimed, its tap call at now_us: COPYING (the copier's), inflight. Then publish and wake it. */
void hub_enc_feed_copy_due(hub_enc_feed_t *f, int i, uint32_t now_us);

/* Audio task: slot i (claimed) was packed in the tap call itself: READY. Then publish. */
void hub_enc_feed_cpu_copied(hub_enc_feed_t *f, int i);

/* Audio task: the claimed slot is published to the copier and the link task. */
void hub_enc_feed_publish(hub_enc_feed_t *f);

/* Audio task: the time hub_enc's callback took, in CPU cycles. */
void hub_enc_feed_cb_time(hub_enc_feed_t *f, uint32_t cycles);

/* Copier task at now_us: the next slot to copy (COPYING), or -1 when it has caught up. Slots torn or released
 * meanwhile, and slots whose tap call is more than the guard ago (torn here, not copied), are passed. Every slot it
 * returns must go to hub_enc_feed_copy_done(). */
int hub_enc_feed_copy_take(hub_enc_feed_t *f, uint32_t now_us);

/* Copier task: the copy into slot i ended at now_us: READY, or TORN after the guard; inflight ends. True when the slot
 * became READY (it was not torn by the next block, by the guard or released by the link task meanwhile). */
bool hub_enc_feed_copy_done(hub_enc_feed_t *f, int i, uint32_t now_us);

/* Link task: the oldest published slot (-1: none), its state and how many are published and not released. */
int hub_enc_feed_peek(hub_enc_feed_t *f, hub_enc_feed_state_t *state, unsigned *backlog);

/* Link task, with peek's backlog: true when the oldest block is not clocked (released at once, a gap for the
 * encoder): more than the backlog limit are published and not released. Below it a late block is still sent. */
bool hub_enc_feed_backlog_skip(const hub_enc_feed_t *f, unsigned backlog);

/* Link task: the oldest slot is done with (sent, skipped or torn); FREE. */
void hub_enc_feed_release(hub_enc_feed_t *f);

/* One report window: differences of the counters since the last call (prev keeps the totals) and the slowest values
 * since the last call (reset to 0). */
typedef struct {
    uint32_t cb_n, cb_sum16, copies_task, copy_us_sum, copies_cpu, torn_next, torn_guard, full;
} hub_enc_feed_totals_t;

typedef struct {
    uint32_t blocks;           /* tap calls */
    uint32_t cb_avg_cycles, cb_max_cycles;
    uint32_t copies_task, copy_avg_us, copy_max_us;
    uint32_t copies_cpu, torn_next, torn_guard, full;
} hub_enc_feed_window_t;

void hub_enc_feed_window(hub_enc_feed_t *f, hub_enc_feed_totals_t *prev, hub_enc_feed_window_t *out);

/* ---- CLEAN in the ENC_LINK line (2026-10-26) ------------------------------------------------------------------- */

/* The link's error counts at one report: the hub's own (cumulative since its boot: bad replies, spi_err, ack_miss,
 * overflow, mcast_err, torn_skip) and the encoder's (cumulative since the encoder's boot, from its reply). */
typedef struct {
    bool up;          /* the link is up at this report */
    uint16_t boot_id; /* the encoder's boot (0: no reply yet) */
    uint32_t hub_errors;
    uint32_t b_rx_bad, b_dropped;
} hub_enc_health_t;

typedef struct {
    bool have;
    hub_enc_health_t last;
} hub_enc_clean_t;

/* One report: the window's new errors (hub and encoder) since the last report, and *clean: the link was up at the last
 * report and at this one, with the same encoder boot, and the window has no new error. Counts from before the window
 * (the hub's start-up, the encoder's earlier sessions) never stop a later window from being clean. */
uint32_t hub_enc_clean_window(hub_enc_clean_t *c, const hub_enc_health_t *now, bool *clean);

/* ---- the link task's events, printed by the reporter (2026-10-30) ---------------------------------------------- */

/* The link task never logs (docs/p4-enc.md section 10 "Priorities and the console"): a log call waits for the
 * console, which a task printing a long line holds while it spins on the UART at the waiter's priority. Its link
 * UP/DOWN changes go into this queue (one writer, the link task; one reader, the reporter task), with the time of
 * the change; a change that finds the queue full is counted in lost. */
#define HUB_ENC_EVENTS 8u

typedef struct {
    bool up;          /* the link went UP (true) or DOWN */
    uint16_t boot_id; /* the encoder's boot in its last reply (0: none) */
    uint8_t state;    /* the encoder's state in its last reply */
    int64_t t_us;     /* esp_timer time of the change */
} hub_enc_event_t;

typedef struct {
    atomic_uint w, r;
    atomic_uint lost;
    hub_enc_event_t ev[HUB_ENC_EVENTS];
} hub_enc_events_t;

void hub_enc_events_init(hub_enc_events_t *q);

/* Link task: false when the queue is full (the event is dropped and counted in lost). */
bool hub_enc_events_put(hub_enc_events_t *q, const hub_enc_event_t *e);

/* Reporter task: the oldest event, or false when there is none. */
bool hub_enc_events_take(hub_enc_events_t *q, hub_enc_event_t *out);

/* Reporter task: events dropped since the last call (then 0 again). */
uint32_t hub_enc_events_lost(hub_enc_events_t *q);

#ifdef __cplusplus
}
#endif
