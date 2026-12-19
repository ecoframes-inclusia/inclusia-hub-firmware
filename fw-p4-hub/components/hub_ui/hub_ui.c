/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_ui — touchscreen settings and monitoring UI (study pp.22-24), see docs/ui.md.
 * Everything runs in the LVGL task (core 1, low priority). The UI only reads status snapshots and
 * acts through hub_ui_ops_t; if the display is missing or fails, the hub runs headless.
 */
#include "hub_ui.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "ui_display.h"
#include "ui_perf.h"
#include "ui_screens.h"

static const char *TAG = "hub_ui";

#define START_STACK 8192

/* The display comes up in a task of its own (core and priority of the LVGL task), so a panel's power-up
 * (the 7inch (H): 1 s) never holds up the hub's start: hub_ui_start returns at once. */
static void start_task(void *arg)
{
    const hub_ui_ops_t *ops = arg;
#if CONFIG_HUB_UI_START_DELAY_MS > 0
    vTaskDelay(pdMS_TO_TICKS(CONFIG_HUB_UI_START_DELAY_MS)); /* after the hub's own start (Kconfig help) */
#endif
    /* What the screen costs in internal (DMA-capable) RAM and in PSRAM: one line for the bench. The start
     * task's own stack is freed afterwards and not counted. */
    const size_t dma0 = heap_caps_get_free_size(MALLOC_CAP_DMA);
    const size_t ext0 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    lv_display_t *disp = NULL;
    long screens_dma = 0; /* DMA-capable RAM the screens themselves took (ui_display logs its own steps) */
    esp_err_t err = ui_display_start(&disp);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "display unavailable (%s): running headless", esp_err_to_name(err));
    } else if (!lvgl_port_lock(2000)) {
        ESP_LOGE(TAG, "LVGL lock timeout");
    } else {
        const size_t before = heap_caps_get_free_size(MALLOC_CAP_DMA);
        ui_screens_create(disp, ops);
        screens_dma = (long)before - (long)heap_caps_get_free_size(MALLOC_CAP_DMA);
#if CONFIG_HUB_UI_PERF_DRIVER
        ui_perf_driver_start(); /* bench only (variants panel7hperf, panel7hperf20) */
#endif
        ui_display_started();
        lvgl_port_unlock();
        ESP_LOGI(TAG, "UI running: EcoFrames Inclusia Hub touchscreen");
    }
    ESP_LOGI(TAG,
             "screen cost: DMA-capable RAM %ld B (screens %ld B; free %u -> %u B, lowest %u B), PSRAM %ld B; "
             "LVGL pool %s, LVGL stack %s",
             (long)dma0 - (long)heap_caps_get_free_size(MALLOC_CAP_DMA), screens_dma, (unsigned)dma0,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_DMA),
             (long)ext0 - (long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
#if CONFIG_HUB_UI_LVGL_PSRAM
             "PSRAM",
#else
             "internal",
#endif
#if CONFIG_HUB_UI_TASK_STACK_PSRAM
             "PSRAM"
#else
             "internal"
#endif
    );
    vTaskDeleteWithCaps(NULL);
}

esp_err_t hub_ui_start(const hub_ui_ops_t *ops)
{
    if (ops == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#if CONFIG_HUB_UI_TASK_STACK_PSRAM
    const UBaseType_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
#else
    const UBaseType_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
#endif
    if (xTaskCreatePinnedToCoreWithCaps(start_task, "hub_ui_start", START_STACK, (void *)ops,
                                        CONFIG_HUB_UI_TASK_PRIORITY, NULL, CONFIG_HUB_UI_TASK_CORE,
                                        caps) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the UI start task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
