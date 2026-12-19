/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * fw-p4-panel: the touchscreen on its own P4 (docs/panel.md). The C6 is held in reset first (ADR-0005), then the local copy
 * of the hub, then the hub's own hub_ui behind panel_ops. The copy is filled by the link to the hub (variant link,
 * panel_link) or by recorded answers (variant demo, no wire). With neither this board drives no wire at all.
 */
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hub_ui.h"
#include "panel_demo.h"
#include "panel_link.h"
#include "panel_ops.h"
#include "panel_store.h"
#include "sdkconfig.h"

static const char *TAG = "panel";

#if CONFIG_PANEL_DEMO
extern const char show_status_start[] asm("_binary_show_status_json_start");
extern const char show_status_end[] asm("_binary_show_status_json_end");
extern const char faults_status_start[] asm("_binary_faults_status_json_start");
extern const char faults_status_end[] asm("_binary_faults_status_json_end");
extern const char show_info_start[] asm("_binary_show_info_json_start");
extern const char show_info_end[] asm("_binary_show_info_json_end");
extern const char show_listeners_start[] asm("_binary_show_listeners_json_start");
extern const char show_listeners_end[] asm("_binary_show_listeners_json_end");

/* target_add_binary_data(... TEXT) ends each with a NUL it counts: without it, for the JSON reader. */
#define TEXT_LEN(start, end) ((size_t)((end) - (start)) - 1u)

#define DEMO_TICK_MS    100
#define DEMO_TASK_STACK 8192 /* it parses a status when the demo changes answer: nested readers, sscanf */
#define DEMO_TASK_PRIO  2

static void demo_task(void *arg)
{
    for (;;) {
        panel_demo_tick();
        vTaskDelay(pdMS_TO_TICKS(DEMO_TICK_MS));
    }
}
#endif

/* The C6 only offers 2.4 GHz Wi-Fi, which would share the air with Auracast (ADR-0005). As fw-p4-hub's board_init(). */
static void hold_c6_in_reset(void)
{
#if CONFIG_PANEL_C6_ENABLE_GPIO >= 0
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_PANEL_C6_ENABLE_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level(CONFIG_PANEL_C6_ENABLE_GPIO, 0);
    ESP_LOGI(TAG, "ESP32-C6 held in reset (GPIO%d low)", CONFIG_PANEL_C6_ENABLE_GPIO);
#endif
}

void app_main(void)
{
    hold_c6_in_reset();
    ESP_ERROR_CHECK(panel_store_init());

#if CONFIG_PANEL_DEMO
    const panel_demo_answers_t answers = {
        .status = show_status_start,
        .status_len = TEXT_LEN(show_status_start, show_status_end),
        .faults_status = faults_status_start,
        .faults_status_len = TEXT_LEN(faults_status_start, faults_status_end),
        .info = show_info_start,
        .info_len = TEXT_LEN(show_info_start, show_info_end),
        .listeners = show_listeners_start,
        .listeners_len = TEXT_LEN(show_listeners_start, show_listeners_end),
        .rotate_s = CONFIG_PANEL_DEMO_ROTATE_S,
    };
    (void)panel_demo_load(&answers);
    if (xTaskCreatePinnedToCore(demo_task, "panel_demo", DEMO_TASK_STACK, NULL, DEMO_TASK_PRIO, NULL, 0) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the demo task: the pages stand still");
    }
    ESP_ERROR_CHECK(hub_ui_start(panel_ops_get(panel_demo_send)));
#elif CONFIG_PANEL_LINK
    const esp_err_t err = panel_link_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "no link (%s): every action says hub not answering", esp_err_to_name(err));
    }
    panel_ops_set_listeners_hook(err == ESP_OK ? panel_link_want_listeners : NULL);
    ESP_ERROR_CHECK(hub_ui_start(panel_ops_get(err == ESP_OK ? panel_link_send : NULL)));
#else
    ESP_LOGW(TAG, "neither the link nor the demo in this image: the pages stay empty");
    ESP_ERROR_CHECK(hub_ui_start(panel_ops_get(NULL)));
#endif
}
