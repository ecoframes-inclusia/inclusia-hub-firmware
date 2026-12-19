/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * panel_wire on a UART, see include/panel_wire_esp.h.
 *
 * Lines go to the console through a second task: at 115200 a line takes about 17 ms, in which 2 Mbaud brings 3.4 KB,
 * more than the RX ring, and the test would blame the wire.
 */
#include "panel_wire_esp.h"

#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define RX_RING        2048 /* larger than the real link's: the test sends back to back, both ways */
#define EVENT_QUEUE    64
#define RX_FULL_THRESH 32 /* as the real link (link-protocol.md) */
#define LINES_QUEUED   8
#define TASK_STACK     6144
#define PRINT_STACK    3072
#define TASK_CORE      1
#define JUMPER_POLL_MS 200
#define JUMPER_SAY_MS  2000

static const char *TAG = "panelwire";

static struct {
    panel_wire_esp_cfg_t cfg;
    panel_wire_t *w;
    QueueHandle_t events;
    QueueHandle_t lines;
} s;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void io_set_baud(void *arg, uint32_t baud)
{
    uart_set_baudrate(s.cfg.uart_port, baud);
}

static uint32_t io_get_baud(void *arg)
{
    uint32_t baud = 0;
    uart_get_baudrate(s.cfg.uart_port, &baud);
    return baud;
}

static void io_connect_tx(void *arg)
{
    uart_set_pin(s.cfg.uart_port, s.cfg.tx_gpio, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
}

static void io_flush_rx(void *arg)
{
    uart_flush_input(s.cfg.uart_port);
    xQueueReset(s.events);
}

static void io_write(void *arg, const uint8_t *data, size_t len)
{
    uart_write_bytes(s.cfg.uart_port, data, len);
}

static void io_print(void *arg, const char *line)
{
    char copy[PANEL_WIRE_LINE_MAX];
    strncpy(copy, line, sizeof copy - 1u);
    copy[sizeof copy - 1u] = '\0';
    xQueueSend(s.lines, copy, 0); /* a full queue loses a line; the RESULT line comes again every minute */
}

static void print_task(void *arg)
{
    char line[PANEL_WIRE_LINE_MAX];
    for (;;) {
        if (xQueueReceive(s.lines, line, portMAX_DELAY) == pdTRUE) {
            ESP_LOGI(TAG, "%s", line);
        }
    }
}

static void pin_input(int gpio, bool pullup)
{
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = pullup ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
    };
    gpio_config(&io);
}

/* T1: does driving TX move RX? Only after the C6 is held in reset (the caller's board_init()). */
static bool jumper_seen(void)
{
    const int tx = s.cfg.tx_gpio;
    const int rx = s.cfg.rx_gpio;
    gpio_set_direction(tx, GPIO_MODE_OUTPUT);
    gpio_set_level(tx, 0);
    esp_rom_delay_us(100);
    const int low = gpio_get_level(rx);
    gpio_set_level(tx, 1);
    esp_rom_delay_us(100);
    const int high = gpio_get_level(rx);
    gpio_set_direction(tx, GPIO_MODE_INPUT);
    return low == 0 && high == 1;
}

/* The pins' own state before the UART takes them: what the plan's T1 asks of GPIO36. */
static void pin_check(void)
{
    const int tx = s.cfg.tx_gpio;
    const int rx = s.cfg.rx_gpio;
    pin_input(tx, false);
    pin_input(rx, false);
    vTaskDelay(pdMS_TO_TICKS(10));
    const int idle = gpio_get_level(rx);
    ESP_LOGI(TAG, "PANELWIRE pin check: RX GPIO%d reads %d with no pull of ours and TX GPIO%d an input", rx, idle, tx);
    if (s.cfg.mode != PANEL_WIRE_LOOP) {
        return;
    }
    if (idle == 0) {
        ESP_LOGW(TAG, "PANELWIRE pin check FAIL: GPIO%d should read 1 here (its 10 k pull-up on the module)", rx);
    }
    uint32_t said = now_ms() - JUMPER_SAY_MS;
    while (!jumper_seen()) {
        if (now_ms() - said >= JUMPER_SAY_MS) {
            said = now_ms();
            ESP_LOGI(TAG, "PANELWIRE waiting for one jumper: GPIO%d to GPIO%d", tx, rx);
        }
        vTaskDelay(pdMS_TO_TICKS(JUMPER_POLL_MS));
    }
    ESP_LOGI(TAG, "PANELWIRE jumper seen: GPIO%d follows GPIO%d", rx, tx);
}

static void drain_events(void)
{
    uart_event_t e;
    while (xQueueReceive(s.events, &e, 0) == pdTRUE) {
        switch (e.type) {
        case UART_FIFO_OVF:
            panel_wire_uart_error(s.w, PANEL_WIRE_UART_FIFO_OVF);
            break;
        case UART_BUFFER_FULL:
            panel_wire_uart_error(s.w, PANEL_WIRE_UART_RING_FULL);
            break;
        case UART_FRAME_ERR:
            panel_wire_uart_error(s.w, PANEL_WIRE_UART_FRAME);
            break;
        case UART_PARITY_ERR:
            panel_wire_uart_error(s.w, PANEL_WIRE_UART_PARITY);
            break;
        case UART_BREAK:
            panel_wire_uart_error(s.w, PANEL_WIRE_UART_BREAK);
            break;
        default:
            break;
        }
    }
}

static void wire_task(void *arg)
{
    pin_check();

    /* Installed here, on core 1: the driver's interrupt follows the installing core. */
    const uart_config_t uc = {
        .baud_rate = PANEL_WIRE_BASE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_driver_install(s.cfg.uart_port, RX_RING, 0, EVENT_QUEUE, &s.events, 0);
    if (err == ESP_OK) {
        err = uart_param_config(s.cfg.uart_port, &uc);
    }
    if (err == ESP_OK) {
        err = uart_set_pin(s.cfg.uart_port, UART_PIN_NO_CHANGE, s.cfg.rx_gpio, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    }
    if (err == ESP_OK) {
        err = uart_set_rx_full_threshold(s.cfg.uart_port, RX_FULL_THRESH);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "PANELWIRE FAIL: UART%d setup: %s", s.cfg.uart_port, esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    if (s.cfg.rx_pullup) {
        gpio_pullup_en(s.cfg.rx_gpio);
    }

    /* The follower keeps its TX pin an input until it has heard a valid frame. */
    const bool drive_now = s.cfg.mode != PANEL_WIRE_FOLLOWER;
    if (drive_now) {
        io_connect_tx(NULL);
    }
    const panel_wire_cfg_t cfg = {s.cfg.mode, s.cfg.seconds, s.cfg.gap_ms, drive_now};
    const panel_wire_io_t io = {io_set_baud, io_get_baud, io_connect_tx, io_flush_rx, io_write, io_print, NULL};
    panel_wire_init(s.w, &cfg, &io, now_ms());
    ESP_LOGI(TAG, "PANELWIRE start: %s, UART%d TX GPIO%d RX GPIO%d, %lu s per speed",
             s.cfg.mode == PANEL_WIRE_LOOP     ? "T1, one jumper"
             : s.cfg.mode == PANEL_WIRE_LEADER ? "T2, the panel's side (leads)"
                                               : "T2, the hub's side (follows)",
             s.cfg.uart_port, s.cfg.tx_gpio, s.cfg.rx_gpio, (unsigned long)s.cfg.seconds);

    uint8_t chunk[256];
    for (;;) {
        const bool sent = panel_wire_step(s.w, now_ms());
        for (;;) {
            const int n = uart_read_bytes(s.cfg.uart_port, chunk, sizeof chunk, 0);
            if (n <= 0) {
                break;
            }
            panel_wire_rx(s.w, chunk, (size_t)n);
        }
        drain_events();
        if (!sent) {
            vTaskDelay(1);
        }
    }
}

esp_err_t panel_wire_esp_start(const panel_wire_esp_cfg_t *cfg)
{
    s.cfg = *cfg;
    s.w = calloc(1, sizeof *s.w);
    s.lines = xQueueCreate(LINES_QUEUED, PANEL_WIRE_LINE_MAX);
    if (s.w == NULL || s.lines == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const unsigned below = cfg->priority > 1u ? cfg->priority - 1u : 1u;
    if (xTaskCreatePinnedToCore(print_task, "panelwire_log", PRINT_STACK, NULL, below, NULL, TASK_CORE) != pdPASS ||
        xTaskCreatePinnedToCore(wire_task, "panelwire", TASK_STACK, NULL, cfg->priority, NULL, TASK_CORE) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
