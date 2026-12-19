/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * NimBLE scanning / periodic-sync helpers for the monitor (private).
 */
#pragma once

#include <stdint.h>

#define MON_SCAN_INTERVAL   160   /* 100 ms (0.625 ms units) */
#define MON_SCAN_WINDOW     160   /* 100 ms: continuous scanning */
#define MON_PA_SYNC_SKIP    0
#define MON_PA_SYNC_TIMEOUT 1000  /* 10 ms units: 10 s without a PA report = sync lost */

int mon_gap_scan_start(void);
int mon_gap_scan_stop(void);
int mon_gap_pa_sync_create(uint8_t addr_type, const uint8_t addr[6], uint8_t sid);
int mon_gap_pa_sync_cancel(void);
int mon_gap_pa_sync_terminate(uint16_t sync_handle);
