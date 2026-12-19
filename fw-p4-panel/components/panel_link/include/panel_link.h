/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * panel_link - the panel's end of its own UART to the hub (ADR-0041; docs/link-protocol.md "The panel link"; docs/panel.md
 * "The link"). link_uart as session master (its heartbeat, link up and down), panel_link_core's rules, and one task that
 * sends the requests, parses the answers into panel_store's back copy and puts PANEL_LEVELS into it. LVGL never waits for
 * any of it, except for an action whose result it shows: at most PANEL_LINK_ACTION_MS, then "hub not answering".
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "panel_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The UART and the task. After panel_store_init(). From then on this board drives its TX pin: the hello. */
esp_err_t panel_link_start(void);

/** panel_ops' sender (panel_sender_t). Runs on the LVGL task. */
bool panel_link_send(const panel_action_t *act, bool wait, char *err, size_t err_len);

/** panel_ops' hook: a page asked for the listeners view, so read it while pages keep asking. Any task, never waits. */
void panel_link_want_listeners(void);

#ifdef __cplusplus
}
#endif
