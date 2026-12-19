/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_display — hardware bring-up for the hub UI: shared I2C bus, backlight MCU, MIPI-DSI panel
 * (ILI9881C 7" or JD9365 10.1"), GT911-compatible touch, esp_lvgl_port with PPA rotation.
 * Private to hub_ui.
 */
#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Get the shared I2C bus (port CONFIG_HUB_UI_I2C_PORT, GPIO7/8), creating it if nobody has yet. */
esp_err_t ui_i2c_bus(i2c_master_bus_handle_t *out);

/**
 * Bring up the display. Returns ESP_ERR_NOT_FOUND when no panel is attached (no backlight MCU on
 * the I2C bus): the hub then runs headless. On success *disp is the landscape LVGL display and
 * the LVGL task is running (use lvgl_port_lock() around every LVGL call from other tasks).
 */
esp_err_t ui_display_start(lv_display_t **disp);

/** The screen has started: no other task takes the LVGL lock from now on (CONFIG_HUB_UI_RENDER_UNLOCK, Kconfig). Call it
 *  holding that lock, as the last thing of the start. */
void ui_display_started(void);

/** Backlight 0..100 %. */
esp_err_t ui_display_set_brightness(int percent);

/** The bench driver (CONFIG_HUB_UI_PERF_DRIVER, ui_perf.c): the screen is lit and the USB stream is closed. */
bool ui_display_quiet(void);

#ifdef __cplusplus
}
#endif
