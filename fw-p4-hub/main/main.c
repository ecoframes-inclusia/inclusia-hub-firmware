/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * fw-p4-hub entry point — boot only (study p.31); the application lives in components/hub_app.
 */
#include "esp_log.h"
#include "nvs_flash.h"

#include "hub_app.h"
#include "hub_logtap.h"

void app_main(void)
{
    /* First, so the log tap (GET /api/v1/log, docs/storage.md "Log tap") holds every line from here on.
     * It logs its own result; without memory the hub runs on and the log requests answer NOT_SUPPORTED. */
    (void)hub_logtap_start();

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    hub_app_run(); /* does not return */
}
