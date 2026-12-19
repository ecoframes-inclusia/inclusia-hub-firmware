/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_ota - STUB until its owning part implements it (see hub_ota.h).
 */
#include "hub_ota.h"

#include "esp_log.h"
#include "sdkconfig.h"

esp_err_t hub_ota_start(void)
{
#if CONFIG_HUB_OTA_ENABLE
    ESP_LOGW("hub_ota", "reserved: an empty stub");
#endif
    return ESP_OK;
}
