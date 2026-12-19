/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * panel_ops - hub_ui_ops_t on the panel: every read from the local copy, every action handed to a sender (the link, or
 * the demo mode). Reads never wait for the link. An action that returns a result waits at most what its sender waits
 * (the link's limit: about 1 s, then "hub not answering").
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "hub_ui.h"
#include "panel_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Carries an action out. wait: the caller shows the result, so answer it (at most about 1 s), else false + err; !wait: queue
 * it and return at once (the result is the next status). err may be NULL. Runs on the LVGL task. */
typedef bool (*panel_sender_t)(const panel_action_t *act, bool wait, char *err, size_t err_len);

/** The ops for hub_ui_start(), with this sender. NULL sender: every action answers "hub not answering". */
const hub_ui_ops_t *panel_ops_get(panel_sender_t sender);

/* Told each time a page reads the listeners view (get_listeners_view), so the link reads them only while one does. Runs
 * on the LVGL task: never waits. */
typedef void (*panel_want_fn_t)(void);

/** The hook above; NULL (the default, the demo mode) for none. Before hub_ui_start(). */
void panel_ops_set_listeners_hook(panel_want_fn_t fn);

#ifdef __cplusplus
}
#endif
