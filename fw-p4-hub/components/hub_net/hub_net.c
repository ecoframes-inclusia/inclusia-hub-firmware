/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_net - STUB until its owning part implements it (see hub_net.h). The IGMP querier (ADR-0038) is in
 * src/querier_lwip.c (CONFIG_HUB_NET_IGMP_QUERIER; without it its calls do nothing and the state is off).
 */
#include "hub_net.h"

#include "esp_log.h"
#include "sdkconfig.h"

esp_err_t hub_net_start(void)
{
#if CONFIG_HUB_NET_ENABLE
    ESP_LOGW("hub_net", "reserved: an empty stub");
#endif
    return ESP_OK;
}
