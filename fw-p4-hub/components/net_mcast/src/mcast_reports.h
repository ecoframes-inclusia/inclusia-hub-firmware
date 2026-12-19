/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The phones' reports on the hub (ADR-0034; docs/multicast.md "Reports from the phones: the hub's side"): the pure part
 * of net_mcast's phone table, host-tested (test/test_mcast_reports.c). One writer (the sender task, from the direct
 * port's report callback) and any number of readers (hub_ctl through net_mcast_get_reports()): the writer reads the
 * table without the lock and takes it only to change a phone; a reader copies the table a few phones at a time under
 * the lock. net_mcast.c keeps the lock (a portMUX), the memory (PSRAM) and the log lines' way out.
 *
 * RAM only, by the phone's random show id, never an address. A phone is forgotten HUB_API_LSN_KEEP_MS after its last
 * REPORT (mcast_reports_sweep clears its slot). The per-stream sums (packets of the windows the phones reported) are
 * the only thing that reaches the hub's log, and they carry no id.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hub_api.h"
#include "net_proto.h"

#define MCAST_REPORTS_STREAMS  HUB_API_LSN_STREAMS /* stream numbers 0 (not sent by the hub) and 1..16 */
#define MCAST_REPORTS_MAX      HUB_API_LSN_PHONES_MAX /* phones kept at most (500) */
#define MCAST_REPORTS_CHUNK    8u                 /* phones copied per hold of the lock (about 450 bytes) */
#define MCAST_REPORTS_LINE_CAP 256               /* one log line (mcast_reports_log_line) */

/* The bytes a phone costs: its hub_api_lsn_phone_t, its id again in the scan array, its last tag. */
#define MCAST_REPORTS_BYTES_PER_PHONE (sizeof(hub_api_lsn_phone_t) + sizeof(uint32_t) + sizeof(uint16_t))

typedef void (*mcast_reports_lock_fn)(void *ctx);

/** Packets of the windows the phones of one stream reported: since the last minute line, or since the film began. */
typedef struct {
    uint32_t reports;  /* REPORTs counted (a repeated tag is not counted twice) */
    uint32_t received, lost, late, concealed;
    int16_t behind_max_ms; /* the latest any phone played (its behind_ms), INT16_MIN = none */
} mcast_reports_sum_t;

typedef struct {
    hub_api_lsn_phone_t *ph; /* cap phones; a free slot has id 0 */
    uint32_t *ids;           /* ph[i].id again, packed for the writer's search (0 = free) */
    uint16_t *tags;          /* the tag of each phone's last REPORT */
    uint16_t cap;
    uint16_t hi;             /* slots 0..hi-1 may be in use (the search stops there) */
    mcast_reports_lock_fn lock, unlock;
    void *lock_ctx;
    uint32_t reports;        /* REPORTs taken (np_direct_hub_t's report callback), since start */
    uint32_t dropped;        /* new phones not kept: the table was full */
    uint32_t repeats;        /* REPORTs with the same tag as the phone's last (a doubled packet): kept, not summed */
    mcast_reports_sum_t win[MCAST_REPORTS_STREAMS];
    mcast_reports_sum_t film[MCAST_REPORTS_STREAMS];
} mcast_reports_t;

/** Per stream at one moment: the kept phones by state, those playing by path, playing ones late by 40 ms or more. */
typedef struct {
    uint16_t phones, direct, multicast, silent, left, late40;
} mcast_reports_count_t;

/** Set up over caller-owned arrays of cap entries (zeroed here). lock/unlock may be NULL (one task only). */
void mcast_reports_init(mcast_reports_t *t, hub_api_lsn_phone_t *ph, uint32_t *ids, uint16_t *tags, uint16_t cap,
                        mcast_reports_lock_fn lock, mcast_reports_lock_fn unlock, void *lock_ctx);

typedef enum {
    MCAST_REPORTS_KEPT = 0,   /* a known phone, its entry updated */
    MCAST_REPORTS_NEW,        /* a new phone, kept */
    MCAST_REPORTS_DROPPED,    /* a new phone, the table full: not kept (dropped + 1) */
} mcast_reports_take_t;

/**
 * The writer: one REPORT that passed np_direct_hub_rx's checks. stream = the hub's stream number 1..16, 0 for a group
 * and port the hub does not send. The phone's entry becomes this REPORT (hub_api_lsn_phone_t's rules: left = the last
 * flag, reports_lost += hub_api_lsn_tag_gap); a new phone takes a free or forgotten slot. The stream's sums grow by the
 * REPORT's counts unless it repeats the phone's last tag. O(hi) without the lock, then one entry under it.
 */
mcast_reports_take_t mcast_reports_take(mcast_reports_t *t, const np_direct_report_t *r, unsigned stream,
                                        uint32_t now_ms);

/** The writer: forget the phones whose last REPORT is older than HUB_API_LSN_KEEP_MS (their slots cleared). Returns
 *  how many. */
unsigned mcast_reports_sweep(mcast_reports_t *t, uint32_t now_ms);

/** The writer: forget every phone (the sums and counters stay). */
void mcast_reports_clear(mcast_reports_t *t);

/**
 * Any reader: copy at most max kept phones (not forgotten at now_ms) into out, in table order, MCAST_REPORTS_CHUNK at
 * a time under the lock: each phone is copied whole, the table may change between two chunks. Returns how many.
 */
size_t mcast_reports_copy(const mcast_reports_t *t, hub_api_lsn_phone_t *out, size_t max, uint32_t now_ms);

/** The writer: the kept phones per stream at now_ms (hub_api_lsn_state). */
void mcast_reports_count(const mcast_reports_t *t, uint32_t now_ms, mcast_reports_count_t out[MCAST_REPORTS_STREAMS]);

/** loss over a sum in per mille: 1000 (lost + late) / (received + lost), rounded half up, at most 1000; 0 without
 *  packets (hub_api_lsn_loss_pml's rule over many windows). */
uint16_t mcast_reports_sum_loss_pml(const mcast_reports_sum_t *s);

/**
 * The hub's log lines (no ids). Line 0 is the head: "listeners: 37 phones (30 direct, 7 multicast), 1 silent, 2 left;
 * <what> 1830 REPORTs" (what = "last 60 s:" or "film ended:"); then one line per stream (1..16, then 0) that has kept
 * phones or a sum: "listeners: stream 1: 14 phones (12 direct, 2 multicast), 1 silent, 0 left, 1 late by 40 ms or
 * more; 840 REPORTs, loss 0.3 % (lost 12, late 3 of 50400), behind max 140 ms" (stream 0: "stream -", a stream the hub
 * does not send; "behind max" only with a REPORT counted).
 * Writes line `k` of the set into buf and returns true, false past the last line. counts from mcast_reports_count,
 * sums = t->win or t->film.
 */
bool mcast_reports_log_line(const mcast_reports_count_t counts[MCAST_REPORTS_STREAMS],
                            const mcast_reports_sum_t sums[MCAST_REPORTS_STREAMS], const char *what, unsigned k,
                            char *buf, size_t cap);

/** Zero a set of sums (the minute's after its lines, the film's at its end). */
void mcast_reports_sums_reset(mcast_reports_sum_t sums[MCAST_REPORTS_STREAMS]);

/** True when any stream of the set has a REPORT counted. */
bool mcast_reports_sums_any(const mcast_reports_sum_t sums[MCAST_REPORTS_STREAMS]);
