/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_confirm - the hub confirmation dialog (ADR-0006, docs/control-api.md "Hub confirmation"),
 * shared by the themes.
 *
 * Leaving show mode from the laptop cable or the LAN is not done at once: the hub waits up to 60 s
 * for a tap on the touchscreen. While a request waits (UI_PENDING_ID != 0) this dialog covers the
 * whole screen, on every page and in show mode: who asks and what, the seconds left, DECLINE and
 * CONFIRM (UI_ACT_PENDING_DECLINE / _CONFIRM, so the rules stay ui_actions'). CONFIRM takes taps only
 * after the dialog has shown for 1 s, so a finger already busy on the page cannot confirm by chance.
 * The dialog closes after an answer, when the request expires or is answered elsewhere, and comes
 * back after a theme switch while the request still waits. Private to hub_ui.
 */
#pragma once

#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_CONFIRM_ARM_MS 1000 /* CONFIRM ignores taps for this long after the dialog opens */

/* A button in the theme's look: text in (or on) `color`, size in pixels (ui_route_style_t.button). */
typedef lv_obj_t *(*ui_confirm_button_t)(lv_obj_t *parent, const char *text, uint32_t color, int32_t w, int32_t h);

/**
 * `scr` (the theme's screen) hosts the dialog; call it last in the theme's build(), after
 * ui_kit_begin() and the widgets. `quiet` colours DECLINE, `warn` CONFIRM.
 */
void ui_confirm_host(lv_obj_t *scr, ui_confirm_button_t button, uint32_t quiet, uint32_t warn);

/** The open dialog (the preview's self-test and shots), NULL while none shows. */
lv_obj_t *ui_confirm_dialog(void);

#ifdef __cplusplus
}
#endif
