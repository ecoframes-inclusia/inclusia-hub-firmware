/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_console - the laptop cable (docs/hubctl.md): request lines in, one JSON answer line out, on the
 * P4's USB Serial/JTAG port (the kit's "USB1.1 Type-C", H2). The answers are console_api's.
 *
 * The log stays on the UART console (the CH343P "Type-C UART", H1): sdkconfig.d/hubctl.defaults
 * turns the secondary log console on USB Serial/JTAG off, and this component refuses to start when a
 * build puts log output on this port anyway (a log line inside an answer would break it).
 */
#include "hub_console.h"

#include "esp_log.h"
#include "sdkconfig.h"

#if CONFIG_HUB_CONSOLE_ENABLE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console_api.h"
#include "console_hub.h"
#include "driver/usb_serial_jtag.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define REQUEST_MAX      25600 /* a request; profile_save's text (8192 bytes at most) URL-encoded, 3 bytes each */
#define ANSWER_BUF       32768 /* in PSRAM: any status of a show's texts (about 31 KB at most with sixteen versions,
                                  eight caption lists and a now_playing, 2026-11-02; console_api.h); a profile file,
                                  JSON-escaped, up to twice its size; the log goes out in pieces of this size */
#define TASK_STACK       8192  /* console_api, hub_ctl_do() and the snapshot's copies (about 1 KB) */
#define TASK_PRIORITY    2     /* like hub_ctl's control task: below audio, USB, links and multicast */
#define TASK_CORE        1     /* core 0 stays for USB audio, I2S and the links (study p.34) */
#define WRITE_TIMEOUT_MS 500   /* a laptop that stops reading loses the rest of an answer */
_Static_assert(ANSWER_BUF >= CONSOLE_STATUS_JSON_MAX + CONSOLE_ANSWER_OVERHEAD, "the cable answers any status");

static const char *TAG = "hub_console";

static struct {
    char *line;
    size_t len;
    bool too_long;
    char *answer;
    console_snapshot_t *snap;
} con;

static void *alloc_psram(size_t n)
{
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p != NULL ? p : malloc(n);
}

/* False when nobody reads: no laptop on the port, or it stopped reading for WRITE_TIMEOUT_MS. */
static bool write_all(void *arg, const char *s, size_t n)
{
    while (n > 0) {
        if (!usb_serial_jtag_is_connected()) {
            return false; /* no laptop on the port: nobody reads the answer */
        }
        const int k = usb_serial_jtag_write_bytes(s, n, pdMS_TO_TICKS(WRITE_TIMEOUT_MS));
        if (k <= 0) {
            return false;
        }
        s += k;
        n -= (size_t)k;
    }
    return true;
}

static void answer_line(void)
{
    static const console_sink_t SINK = {write_all, NULL};
    if (con.len > 0 && con.line[con.len - 1] == '\r') {
        con.len--;
    }
    if (con.len == 0 && !con.too_long) {
        return; /* empty lines get no answer (hubctl resynchronises with GET /api/v1/sync-<nonce>) */
    }
    con.line[con.len] = '\0';
    if (con.too_long) {
        const int n = snprintf(con.answer, ANSWER_BUF,
                               "{\"status\":400,\"body\":{\"ok\":false,\"error\":\"BAD_REQUEST\",\"message\":"
                               "\"The request line is longer than %u bytes.\"}}",
                               (unsigned)(REQUEST_MAX - 1));
        write_all(NULL, con.answer, (size_t)n);
    } else {
        /* The log answers (up to about 550 KB) go out in pieces while the hub reads its log. */
        console_api_answer_to(console_hub(), &CONSOLE_WHO_CABLE, con.snap, con.line, con.answer, ANSWER_BUF, &SINK);
    }
    write_all(NULL, "\n", 1); /* also ends an answer cut short, so the next one starts on its own line */
}

static void console_task(void *arg)
{
    /* Installed here, on core 1: the driver's interrupt follows the installing core. */
    usb_serial_jtag_driver_config_t cfg = {.tx_buffer_size = 4096, .rx_buffer_size = 2048};
    const esp_err_t err = usb_serial_jtag_driver_install(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "USB Serial/JTAG driver: %s - laptop cable off", esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "laptop cable ready on the USB Serial/JTAG port (USB1.1 Type-C)");

    static uint8_t chunk[256];
    for (;;) {
        const int n = usb_serial_jtag_read_bytes(chunk, sizeof chunk, portMAX_DELAY);
        for (int i = 0; i < n; i++) {
            const char ch = (char)chunk[i];
            if (ch == '\n') {
                answer_line();
                con.len = 0;
                con.too_long = false;
            } else if (con.len < REQUEST_MAX - 1) {
                con.line[con.len++] = ch;
            } else {
                con.too_long = true;
            }
        }
    }
}

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
#define LOG_ON_THIS_PORT 1
#else
#define LOG_ON_THIS_PORT 0
#endif

esp_err_t hub_console_start(void)
{
    if (LOG_ON_THIS_PORT) {
        ESP_LOGE(TAG, "the log console also writes to the USB Serial/JTAG port (sdkconfig.d/hubctl.defaults "
                      "turns it off): laptop cable not started");
        return ESP_ERR_INVALID_STATE;
    }
    con.line = alloc_psram(REQUEST_MAX);
    con.answer = alloc_psram(ANSWER_BUF);
    con.snap = alloc_psram(sizeof *con.snap);
    if (con.line == NULL || con.answer == NULL || con.snap == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCore(console_task, "hub_console", TASK_STACK, NULL, TASK_PRIORITY, NULL, TASK_CORE) !=
        pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

#else /* !CONFIG_HUB_CONSOLE_ENABLE */

esp_err_t hub_console_start(void)
{
    return ESP_OK;
}

#endif
