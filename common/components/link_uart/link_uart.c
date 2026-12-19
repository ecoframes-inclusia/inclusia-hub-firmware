/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "link_uart.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "sdkconfig.h"

static const char *TAG = "link_uart";

#define RX_CHUNK        128
#define POLL_MS         10
#define UART_RX_BUF     1024
#define UART_TX_BUF     1024
#define TASK_STACK      4096

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool tx_fn(void *ctx, const uint8_t *frame, size_t len)
{
    link_uart_t *lu = ctx;
    return uart_write_bytes(lu->cfg.port, frame, len) == (int)len;
}

static void on_decoded(void *ctx, const link_header_t *hdr, const uint8_t *payload, size_t len)
{
    link_uart_t *lu = ctx;
    uint32_t act = link_session_on_rx(&lu->sess, hdr, payload, len, now_ms());
    if ((act & LINK_ACT_DELIVER) && lu->cfg.on_frame) {
        lu->cfg.on_frame(lu->cfg.ctx, hdr, payload, len);
    }
    act &= ~(LINK_ACT_DELIVER | LINK_ACT_PING_SENT | LINK_ACT_RETRANSMIT);
    if (act && lu->cfg.on_event) {
        lu->cfg.on_event(lu->cfg.ctx, act);
    }
}

static void link_task(void *arg)
{
    link_uart_t *lu = arg;
    uint8_t buf[RX_CHUNK];

    /* A lone delimiter first, so line noise before power-up cannot corrupt our first frame. */
    const uint8_t delim = 0;
    uart_write_bytes(lu->cfg.port, &delim, 1);

    while (lu->running) {
        int n = uart_read_bytes(lu->cfg.port, buf, sizeof buf, pdMS_TO_TICKS(POLL_MS));
        xSemaphoreTakeRecursive(lu->lock, portMAX_DELAY);
        if (n > 0) {
            link_rx_feed(&lu->rx, buf, (size_t)n, on_decoded, lu);
        }
        uint32_t act = link_session_tick(&lu->sess, now_ms());
        xSemaphoreGiveRecursive(lu->lock);

        act &= ~(LINK_ACT_PING_SENT | LINK_ACT_RETRANSMIT);
        if (act && lu->cfg.on_event) {
            lu->cfg.on_event(lu->cfg.ctx, act);
        }
    }
#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    if (lu->stack_is_psram) {
        vTaskDeleteWithCaps(NULL);
    }
#endif
    vTaskDelete(NULL);
}

esp_err_t link_uart_start(link_uart_t *lu, const link_uart_cfg_t *cfg)
{
    if (lu == NULL || cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(lu, 0, sizeof *lu);
    lu->cfg = *cfg;
    if (lu->cfg.baud <= 0) {
        lu->cfg.baud = LINK_UART_DEFAULT_BAUD;
    }

    const uart_config_t uc = {
        .baud_rate = lu->cfg.baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    const int rx_ring = cfg->rx_ring > 0 ? cfg->rx_ring : UART_RX_BUF;
    const int tx_ring = cfg->tx_ring == LINK_UART_NO_TX_RING ? 0 : (cfg->tx_ring > 0 ? cfg->tx_ring : UART_TX_BUF);
    esp_err_t err = uart_driver_install(cfg->port, rx_ring, tx_ring, 0, NULL, 0);
    if (err == ESP_OK) {
        err = uart_param_config(cfg->port, &uc);
    }
    if (err == ESP_OK) {
        err = uart_set_pin(cfg->port, cfg->tx_gpio, cfg->rx_gpio, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    }
    if (err == ESP_OK && cfg->rx_full_thresh > 0) {
        err = uart_set_rx_full_threshold(cfg->port, cfg->rx_full_thresh);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "UART%d setup failed: %s", (int)cfg->port, esp_err_to_name(err));
        return err;
    }

    lu->lock = xSemaphoreCreateRecursiveMutexStatic(&lu->lock_buf);
    link_rx_init(&lu->rx);
    link_session_init(&lu->sess, cfg->role, tx_fn, lu, now_ms());
    lu->running = true;

    const char *name = cfg->task_name ? cfg->task_name : "link";
    const uint32_t stack = cfg->stack_bytes > 0 ? cfg->stack_bytes : TASK_STACK;
    BaseType_t ok = pdFAIL;
#ifdef CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    if (cfg->stack_in_psram) {
        /* Before the task can reach the end of link_task(). */
        lu->stack_is_psram = true;
        ok = xTaskCreatePinnedToCoreWithCaps(link_task, name, stack, lu, cfg->priority, &lu->task, cfg->core,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        lu->stack_is_psram = ok == pdPASS;
    }
#endif
    if (ok != pdPASS) {
        ok = xTaskCreatePinnedToCore(link_task, name, stack, lu, cfg->priority, &lu->task, cfg->core);
    }
    if (ok != pdPASS) {
        lu->running = false;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "UART%d link up at %d baud (TX %d, RX %d, %s)", (int)cfg->port, lu->cfg.baud, cfg->tx_gpio,
             cfg->rx_gpio, cfg->role == LINK_SESSION_MASTER ? "master" : "slave");
    return ESP_OK;
}

int link_uart_send(link_uart_t *lu, uint8_t type, const uint8_t *payload, size_t len)
{
    xSemaphoreTakeRecursive(lu->lock, portMAX_DELAY);
    int seq = link_session_send(&lu->sess, type, payload, len);
    xSemaphoreGiveRecursive(lu->lock);
    return seq;
}

int link_uart_send_reliable(link_uart_t *lu, uint8_t type, const uint8_t *payload, size_t len)
{
    xSemaphoreTakeRecursive(lu->lock, portMAX_DELAY);
    int seq = link_session_send_reliable(&lu->sess, type, payload, len, now_ms());
    xSemaphoreGiveRecursive(lu->lock);
    return seq;
}

int link_uart_send_ack(link_uart_t *lu, const link_header_t *req, uint8_t result)
{
    xSemaphoreTakeRecursive(lu->lock, portMAX_DELAY);
    int seq = link_session_send_ack(&lu->sess, req, result);
    xSemaphoreGiveRecursive(lu->lock);
    return seq;
}

bool link_uart_is_up(link_uart_t *lu)
{
    return link_session_is_up(&lu->sess);
}

bool link_uart_busy(link_uart_t *lu)
{
    return link_session_busy(&lu->sess);
}

void link_uart_get_stats(link_uart_t *lu, link_rx_stats_t *rx, uint32_t *link_downs, uint32_t *retransmits)
{
    xSemaphoreTakeRecursive(lu->lock, portMAX_DELAY);
    if (rx) {
        *rx = lu->rx.stats;
    }
    if (link_downs) {
        *link_downs = lu->sess.link_downs;
    }
    if (retransmits) {
        *retransmits = lu->sess.retransmits;
    }
    xSemaphoreGiveRecursive(lu->lock);
}
