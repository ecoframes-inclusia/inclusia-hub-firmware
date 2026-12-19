/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_perf - how fast the screen draws (docs/ui.md "Measuring the screen"): one log line per slow refresh, per page
 * build and per tap, and the bench driver of variants panel7hperf / panel7hperf20. Everything runs in the LVGL task;
 * none of it runs while the screen is dark (LVGL draws nothing, builds nothing and reads no touch for the UI then).
 * Private to hub_ui.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "ui_kit.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Time the refreshes of `disp` from now on. Call before any other render callback is added: its RENDER_START must
 *  run first, or a vsync wait counts as layout. */
void ui_perf_attach(lv_display_t *disp);

/** A render callback waited `us` for the panel's vsync: not LVGL's own time. */
void ui_perf_wait_add(int64_t us);

/** The touch read saw a press / a release (the first report of each, in the touch read callback). */
void ui_perf_tap_press(void);
void ui_perf_tap_release(void);
/* The tap has acted before the finger's release (the Inclusia theme's tabs act on the press): the next refreshes show it. */
void ui_perf_tap_acted(void);

typedef void (*ui_perf_build_fn)(lv_obj_t *page, const ui_tokens_t *tk);

/** Build a theme's page with `build` and log how long it took (id: the page's id, ui_theme_t.page_ids). */
void ui_perf_build_page(const char *id, ui_perf_build_fn build, lv_obj_t *page, const ui_tokens_t *tk);

/* ---- the bench driver (CONFIG_HUB_UI_PERF_DRIVER, never in a show image) ---- */

/** Start the driver (LVGL lock held, ui_perf_attach() called): once the screen is lit and quiet it jumps through every
 *  page CONFIG_HUB_UI_PERF_ROUNDS times, holds the first page CONFIG_HUB_UI_PERF_LIVE_S seconds with synthetic meters
 *  moving at 10 Hz, prints one table and ends. Audio or a dark screen starts it again from the beginning. */
void ui_perf_driver_start(void);
/** The driver has printed its table. */
bool ui_perf_driver_done(void);
/** How many page changes it measured on `page`; how many refreshes in the live phase. */
int ui_perf_driver_page_samples(int page);
int ui_perf_driver_live_samples(void);
/** Whole-screen redraws inside the jumps' windows (more than LV_INV_BUF_SIZE areas in one refresh), not counted as a jump's. */
int ui_perf_driver_overflows(void);
/** The most whole-page renders one jump to `page` took (1 = the page is drawn once). */
int ui_perf_driver_page_full_renders(int page);

#ifdef __cplusplus
}
#endif
