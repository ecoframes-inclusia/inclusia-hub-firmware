/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_logtap on the hub: memory (PSRAM when there is some) and the hook in front of the log output
 * (docs/storage.md "Log tap"). The console gets every line first, as without the tap.
 */
#include <stdio.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "hub_logtap.h"
#include "logtap_core.h"
#include "sdkconfig.h"

static const char *TAG = "hub_logtap";

#define FALLBACK_RING_BYTES (16u * 1024u) /* internal RAM, when there is no PSRAM */
#define FALLBACK_HEAD_BYTES (4u * 1024u)

static vprintf_like_t s_prev;

static int tap_vprintf(const char *fmt, va_list ap)
{
    va_list copy;
    va_copy(copy, ap);
    vprintf_like_t prev = s_prev;
    int ret = prev != NULL ? prev(fmt, ap) : vprintf(fmt, ap);
    logtap_vwrite(fmt, copy);
    va_end(copy);
    return ret;
}

static uint32_t now_ms(void)
{
    return esp_log_timestamp();
}

bool hub_logtap_start(void)
{
#if defined(CONFIG_LOG_VERSION_2)
    ESP_LOGW(TAG, "log tap off: it needs CONFIG_LOG_VERSION_1 (one output call per line)");
    return false;
#else
    if (hub_logtap_started()) {
        return true;
    }
    uint32_t ring = (uint32_t)CONFIG_HUB_LOGTAP_RING_KB * 1024u;
    uint32_t head = (uint32_t)CONFIG_HUB_LOGTAP_HEAD_KB * 1024u;
    const char *where = "PSRAM";
    void *mem = heap_caps_malloc(logtap_mem_size(ring, head), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (mem == NULL) {
        ring = FALLBACK_RING_BYTES;
        head = FALLBACK_HEAD_BYTES;
        where = "internal RAM";
        mem = heap_caps_malloc(logtap_mem_size(ring, head), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (mem == NULL) {
        ESP_LOGW(TAG, "log tap off: no memory (GET /api/v1/log answers NOT_SUPPORTED)");
        return false;
    }
    logtap_set_clock(now_ms);
    if (!logtap_init(mem, ring, head)) {
        heap_caps_free(mem);
        return false;
    }
    s_prev = esp_log_set_vprintf(tap_vprintf);
    ESP_LOGI(TAG, "log tap: the first %lu KB and the last %lu KB of this boot's log (%s)",
             (unsigned long)(head / 1024u), (unsigned long)(ring / 1024u), where);
    return true;
#endif
}
