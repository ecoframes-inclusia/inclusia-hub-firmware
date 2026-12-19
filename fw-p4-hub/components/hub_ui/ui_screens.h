/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_screens - entry point of the hub UI: model, actions and the theme at start. Private to hub_ui.
 */
#pragma once

#include "hub_ui.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Build the UI on `disp` and start the refresh timer. Call once, with the LVGL port lock held. */
void ui_screens_create(lv_display_t *disp, const hub_ui_ops_t *ops);

/** Pause or resume the 5 Hz data refresh (the PC preview's self-tests compare pictures of fixed data). */
void ui_screens_hold_refresh(bool hold);
/** ui_screens_hold_refresh(true) is on: a theme with timers of its own reads nothing new either. */
bool ui_screens_refresh_held(void);

/** The screen is dark (no drawing): read the model once a second, no now-playing polling; false restores both. */
void ui_screens_set_dark(bool dark);

#ifdef __cplusplus
}
#endif
