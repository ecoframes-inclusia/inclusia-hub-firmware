/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * monitor — Auracast broadcast monitor (fw-s31-monitor).
 *
 * Scans for Auracast broadcasts, keeps a table of up to MON_MAX_BROADCASTS, and syncs to ONE of
 * them at a time (periodic advertising -> BASE -> BIG with all its BIS), rotating every dwell
 * period. While synced it counts, per broadcast, the SDUs received / lost / flagged erroneous by
 * the controller. Pin mode stays on one broadcast and just closes a counting window every dwell.
 *
 * Threading: every Bluetooth step (GAP events, broadcast-sink and stream callbacks, the dwell
 * timer) runs in the LE Audio stack's own task, so the state machine needs no locks. The table is
 * guarded by a spinlock only for mon_snapshot() copies made by the application task.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MON_MAX_BROADCASTS 8
#define MON_MAX_BIS        4
#define MON_NAME_MAX       32
#define MON_RSSI_UNKNOWN   127

typedef enum {
    MON_ST_SCANNING = 0,
    MON_ST_PA_SYNCING,
    MON_ST_PA_SYNCED,   /* waiting for BASE / BIGInfo */
    MON_ST_STREAMING,
    MON_ST_STOPPING,
} mon_state_t;

typedef struct {
    uint32_t recv;      /* recv callbacks (valid + lost + erroneous) */
    uint32_t valid;
    uint32_t lost;
    uint32_t err;
    uint32_t null_sdu;  /* valid but empty SDUs */
} mon_counts_t;

typedef struct {
    bool used;
    uint32_t broadcast_id;
    char name[MON_NAME_MAX + 1];
    uint8_t addr_type;
    uint8_t addr[6];              /* host (NimBLE) byte order, LSB first */
    uint8_t sid;
    bool encrypted;
    bool sq;
    bool hq;
    int8_t rssi_dbm;              /* smoothed; MON_RSSI_UNKNOWN until the first report */
    uint32_t last_seen_ms;

    /* Most recent counting window (the running one while this broadcast is monitored). */
    mon_counts_t win;
    uint32_t win_ms;
    uint8_t bis_count;
    mon_counts_t win_bis[MON_MAX_BIS];

    /* Since boot. */
    mon_counts_t total;
    uint16_t sync_losses;         /* unexpected PA/BIG sync losses */
    uint16_t sync_failures;       /* PA sync attempts that never established */
    uint32_t windows;             /* completed counting windows */
} mon_bcast_t;

/** Callbacks run in the Bluetooth stack task: copy and return, never block. */
typedef struct {
    const char *name_prefix;      /* "" = every broadcast */
    const char *pin_name;         /* non-empty = only this broadcast, never rotate */
    uint32_t dwell_s;
    /* All streams of a newly synced broadcast started; codec parameters of BIS slot 0. */
    void (*on_stream_started)(uint32_t sample_rate_hz, uint32_t frame_us, uint16_t octets, void *ctx);
    void (*on_stream_stopped)(void *ctx);
    /* One SDU of stream slot bis_slot (0 = lowest BIS index). valid=false: lost or erroneous. */
    void (*on_sdu)(uint8_t bis_slot, const uint8_t *data, uint16_t len, bool valid, void *ctx);
    void *ctx;
} mon_cfg_t;

/** Bring up controller + NimBLE + LE Audio sink and start scanning. Call once. */
esp_err_t mon_start(const mon_cfg_t *cfg);

/**
 * Copy the broadcast table. Returns the number of entries written (<= max); *current is the index
 * (in the copy) of the broadcast being monitored or -1; *state the state machine state;
 * *dwell_elapsed_ms how long the current window has been running.
 */
size_t mon_snapshot(mon_bcast_t *out, size_t max, int *current, mon_state_t *state, uint32_t *dwell_elapsed_ms);

/** Public Bluetooth address (MSB first). */
void mon_get_address(uint8_t addr_msb_first[6]);

const char *mon_state_name(mon_state_t st);

#ifdef __cplusplus
}
#endif
