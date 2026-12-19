/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_panel - the hub's side of the panel's UART (ADR-0041, docs/link-protocol.md "The panel link"): one low-priority
 * task on core 1 that answers the panel's control API requests in frames and pushes the meters at 10 Hz. The hub never
 * waits for the panel, and never drives its TX pin before it has heard the panel. Off by default
 * (CONFIG_HUB_PANEL_ENABLE); the show line gains it only after the film test (ADR-0041 point 7).
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "hub_panel_core.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Starts the task when CONFIG_HUB_PANEL_ENABLE is on, or the bench's wire test when CONFIG_HUB_PANEL_WIRETEST is;
 * otherwise does nothing and returns ESP_OK. Call it after hub_console_start(): it needs hub_ctl and audio_hub up.
 */
esp_err_t hub_panel_start(void);

/** Any task; a copy of counters that may be a little apart. False when the task is not running. */
bool hub_panel_get_stats(hub_panel_stats_t *out);

#ifdef __cplusplus
}
#endif
