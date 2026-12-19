/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_ota - hub firmware updates from the microSD card (a web update is optional and off by
 * default). STUB (CONFIG_HUB_OTA_ENABLE, default off): owned by part p4-ota, contract
 * "ota-guards-and-image-identity", ADR 0008 (reserved).
 *
 * Never while on air, while USB audio streams or in show mode: updates are a pre-show step.
 * Confirming the running image (esp_ota_mark_app_valid_cancel_rollback) stays in hub_app, after
 * every start hook, so an image that crashes while starting is rolled back.
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start hook, called once by hub_app from the main task (core 0) after the microSD card is mounted
 * and hub_ctl holds the boot profile, and BEFORE the audio path: the USB sound card is not
 * enumerated and no S31 has been told to go on air. It may install an update and reboot. ESP_OK
 * when disabled or when there is nothing to do; an error is logged by hub_app and the installed
 * image keeps starting.
 * Limits at this point:
 *  - The running image is not confirmed yet (rollback is on; hub_app confirms it after the last
 *    hook), so on the first boot of a new image esp_ota_begin() refuses with
 *    ESP_ERR_OTA_ROLLBACK_INVALID_STATE. An update file must be versioned (skip it when it matches
 *    the running image) or removed once installed, so it is not installed again on every boot.
 *  - Main-task stack only (CONFIG_ESP_MAIN_TASK_STACK_SIZE, 3584 bytes): large buffers go on the heap
 *    or into a helper task. The main task is not watched by the task watchdog yet, but the core-0
 *    idle task is: long flash work must block or yield, never spin.
 */
esp_err_t hub_ota_start(void);

#ifdef __cplusplus
}
#endif
