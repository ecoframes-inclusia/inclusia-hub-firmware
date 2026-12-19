/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_panel - see include/hub_panel.h. The rules are hub_panel_core's; this file gives them the UART, the control API
 * and the meters.
 *
 * The driver is installed inside the task, so its interrupt is on core 1 with it. It has an RX ring of 256 bytes and no
 * TX ring, so the meters wait at most one frame (docs/link-protocol.md). link_uart is not used: it connects TX at start,
 * runs its callback under a mutex, waits for ring space and has a fixed timeout.
 *
 * The task sleeps on the driver's event queue: it wakes when bytes arrive, at the core's next deadline
 * (hub_panel_core_wait_ms: LEVELS, RX back on, the silence release, the flood window) or after 1 s. It no longer polls
 * every 10 ms: with no panel it wakes about once a second, in a session about 10-15 times (fwrefactor Q4, 2026-11-12).
 *
 * The stack is in PSRAM with everything else, which costs one rule: ESP-IDF asserts on any flash operation from this
 * task, so the hub would reboot. Nothing an action runs writes to flash today (hub_ctl and hub_storage use the SD card);
 * an action that does must hand the write to another task.
 */
#include "hub_panel.h"

#include "esp_log.h"
#include "sdkconfig.h"

#if CONFIG_HUB_PANEL_ENABLE || CONFIG_HUB_PANEL_WIRETEST
#ifndef CONFIG_BOARD_PANEL_UART_PORT
/* Until pins' CONFIG_BOARD_PANEL_*: ADR-0041's provisional pins. */
#define CONFIG_BOARD_PANEL_UART_PORT 3
#define CONFIG_BOARD_PANEL_TX_GPIO   6
#define CONFIG_BOARD_PANEL_RX_GPIO   36
#endif
#endif

static const char *TAG = "hub_panel";

#if CONFIG_HUB_PANEL_ENABLE

#include <stdio.h>
#include <string.h>

#include "audio_hub.h"
#include "console_api.h"
#include "console_hub.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "hal/uart_ll.h"
#include "hub_api.h"
#include "hub_ctl.h"
#include "router.h"
#include "show_profile.h"

#define PORT            CONFIG_BOARD_PANEL_UART_PORT
#define TX_GPIO         CONFIG_BOARD_PANEL_TX_GPIO
#define RX_GPIO         CONFIG_BOARD_PANEL_RX_GPIO
#define RX_RING         256
#define RX_FULL_THRESH  32 /* the default 120 leaves 40 us at 2 Mbaud; this leaves 480 us */
#define ANSWER_BUF      32768 /* as the laptop cable: any status */
#define TASK_STACK      8192  /* as the laptop cable: console_api, hub_ctl_do() and the snapshot's copies */
#define TASK_PRIORITY   2     /* below net_mcast, tcpip, the link and the copier */
#define TASK_CORE       1     /* core 0 stays the audio's */
#define IDLE_WAIT_MAX_MS 1000 /* the longest sleep with nothing due; bytes wake the task at once */
#define UART_EVENTS     8     /* the driver's event queue: the task sleeps on it instead of polling every 10 ms */
#define TX_DONE_WAIT_MS 5     /* the longest frame takes 2.7 ms at 921600: longer means something is wrong */
#define PROFILE_EVERY_MS 1000 /* which broadcasts are on: often enough for a meter */
#define STATS_EVERY_MS  60000
#define RX_INTR_MASK    (UART_INTR_RXFIFO_FULL | UART_INTR_RXFIFO_TOUT | UART_INTR_BRK_DET | UART_INTR_RXFIFO_OVF)
_Static_assert(ANSWER_BUF >= CONSOLE_STATUS_JSON_MAX + CONSOLE_ANSWER_OVERHEAD, "the panel gets any status");
_Static_assert(ANSWER_BUF >= CONSOLE_STREAM_MIN, "console_api_answer_to()'s smallest buffer");

/* Who asks: the touchscreen, by another road, so leaving show mode works and the journal says "touch panel". */
static const hub_api_who_t WHO = {HUB_API_FROM_TOUCH, "panel", NULL};

static struct {
    hub_panel_core_t *core;
    char *answer;
    console_snapshot_t *snap;
    audio_hub_stats_t *audio;
    show_profile_t *profile;
    uint32_t t_profile;
    bool have_profile;
    volatile bool running;
    QueueHandle_t events; /* the UART driver's: data, FIFO overflow, ring full, break */
    uint32_t wakes;       /* since the last minute line */
} s;

static void *alloc_psram(size_t n)
{
    return heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

static uint32_t now_ms(void *arg)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void io_connect_tx(void *arg)
{
    uart_set_pin(PORT, TX_GPIO, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    ESP_LOGI(TAG, "panel heard: GPIO%d drives the wire", TX_GPIO);
}

static void io_release_tx(void *arg)
{
    gpio_set_direction(TX_GPIO, GPIO_MODE_INPUT);
    ESP_LOGW(TAG, "panel silent for %u ms: GPIO%d back to an input", LINK_PANEL_SILENCE_MS, TX_GPIO);
}

static void io_rx_off(void *arg)
{
    uart_disable_intr_mask(PORT, RX_INTR_MASK);
    ESP_LOGW(TAG, "noise or a flood on the panel's wire: RX off for %u ms", LINK_PANEL_RX_OFF_MS);
}

static void io_rx_on(void *arg)
{
    uart_flush_input(PORT);
    uart_enable_intr_mask(PORT, RX_INTR_MASK);
}

static bool io_write(void *arg, const uint8_t *data, size_t len)
{
    /* A send never holds this task for longer than a frame; a UART that does not drain costs a frame instead. */
    if (uart_wait_tx_done(PORT, pdMS_TO_TICKS(TX_DONE_WAIT_MS)) != ESP_OK) {
        return false;
    }
    return uart_write_bytes(PORT, data, len) == (int)len;
}

static size_t io_read(void *arg, uint8_t *data, size_t cap)
{
    const int n = uart_read_bytes(PORT, data, cap, 0);
    return n > 0 ? (size_t)n : 0;
}

static bool sink_write(void *arg, const char *data, size_t len)
{
    return hub_panel_core_answer_write(s.core, data, len);
}

static void io_answer(void *arg, char *line)
{
    static const console_sink_t SINK = {sink_write, NULL};
    console_api_answer_to(console_hub(), &WHO, s.snap, line, s.answer, ANSWER_BUF, &SINK);
}

static void copy_field(char *dst, size_t cap, const char *src)
{
    memset(dst, 0, cap);
    memcpy(dst, src, strnlen(src, cap - 1u));
}

/* The version text's first eight hex digits; 0 when it is not a commit (as the S31 reports it). */
static uint32_t git_hash_of(const char *version)
{
    uint32_t h = 0;
    for (int i = 0; i < 8; i++) {
        const char ch = version[i];
        if (ch >= '0' && ch <= '9') {
            h = (h << 4) | (uint32_t)(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            h = (h << 4) | (uint32_t)(ch - 'a' + 10);
        } else {
            return 0;
        }
    }
    return h;
}

static void io_hello_ack(void *arg, link_hello_ack_t *out)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    out->chip_rev_major = (uint8_t)(chip.revision / 100);
    out->chip_rev_minor = (uint8_t)(chip.revision % 100);
    const esp_app_desc_t *d = esp_app_get_description();
    copy_field(out->fw_version, sizeof out->fw_version, d->version);
    out->git_hash = git_hash_of(d->version);
}

static void io_levels(void *arg, link_panel_levels_t *out)
{
    const uint32_t now = now_ms(NULL);
    if (!s.have_profile || now - s.t_profile >= PROFILE_EVERY_MS) {
        hub_ctl_get_profile(s.profile);
        s.have_profile = true;
        s.t_profile = now;
    }
    audio_hub_get_stats(s.audio);
    const audio_hub_stats_t *a = s.audio;
    const bool streaming = a->state == HUB_IN_RUN;

    hub_panel_meter_t streams[LINK_PANEL_MAX_STREAMS];
    unsigned n_streams = 0;
    /* As status.broadcasts: stream i + 1 is the output its profile gives broadcast i. */
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *b = &s.profile->bcast[i];
        const int o = b->enabled ? hub_api_output_of(s.profile, i) : -1;
        hub_panel_meter_t *m = &streams[n_streams++];
        memset(m, 0, sizeof *m);
        if (o >= 0 && o < ROUTER_OUTPUTS) {
            const int bus = o / ROUTER_SIDES;
            const int side = o % ROUTER_SIDES;
            m->on = true;
            m->rms_dbfs = a->out_rms_dbfs[bus][side];
            m->peak_dbfs = a->out_peak_dbfs[bus][side];
            m->clipping = a->out_clipping[bus][side];
            m->silent = streaming && a->out_silent[bus][side];
        }
    }
    for (unsigned i = 0; i < a->phone_feeds && n_streams < LINK_PANEL_MAX_STREAMS; i++) {
        hub_panel_meter_t *m = &streams[n_streams++];
        m->on = a->phone12_on[i];
        m->rms_dbfs = a->phone12_rms_dbfs[i];
        m->peak_dbfs = a->phone12_peak_dbfs[i];
        m->clipping = a->phone12_clipping[i];
        m->silent = streaming && a->phone12_silent[i];
    }
    hub_panel_meter_t inputs[LINK_PANEL_MAX_INPUTS];
    unsigned n_inputs = 0;
    for (unsigned c = 0; c < a->in_channels && n_inputs < LINK_PANEL_MAX_INPUTS; c++) {
        hub_panel_meter_t *m = &inputs[n_inputs++];
        m->on = true;
        m->rms_dbfs = a->in16_rms_dbfs[c];
        m->peak_dbfs = a->in16_peak_dbfs[c];
        m->clipping = a->in16_clipping[c];
        m->silent = streaming && a->in16_silent[c];
    }
    hub_ctl_status_t st;
    hub_ctl_get_status(&st);
    hub_panel_levels_fill(out, streams, n_streams, inputs, n_inputs, hub_ctl_change_count(), st.pending.id);
}

static void log_stats(void)
{
    const hub_panel_stats_t *t = &s.core->stats;
    ESP_LOGI(TAG,
             "sent %lu dropped %lu, requests %lu (dropped %lu, replaced %lu), answers %lu, levels %lu (late max %lu ms), "
             "build max %lu ms, answer max %lu ms, TX on %lu off %lu, RX off %lu, bad %lu",
             (unsigned long)t->frames_sent, (unsigned long)t->frames_dropped, (unsigned long)t->requests,
             (unsigned long)t->requests_dropped, (unsigned long)t->replaced, (unsigned long)t->answers,
             (unsigned long)t->levels, (unsigned long)t->levels_late_ms_max, (unsigned long)t->build_ms_max,
             (unsigned long)t->answer_ms_max, (unsigned long)t->tx_connects, (unsigned long)t->tx_releases,
             (unsigned long)t->rx_offs,
             (unsigned long)(s.core->rx.stats.err_cobs + s.core->rx.stats.err_crc + s.core->rx.stats.err_short +
                             s.core->rx.stats.err_length + s.core->rx.stats.err_overflow));
}

static void panel_task(void *arg)
{
    const size_t free_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const uart_config_t uc = {
        .baud_rate = CONFIG_HUB_PANEL_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    /* Installed here, on core 1: the driver's interrupt follows the installing core. No TX pin: GPIO6 stays an input. */
    esp_err_t err = uart_driver_install(PORT, RX_RING, 0, UART_EVENTS, &s.events, 0);
    if (err == ESP_OK) {
        err = uart_param_config(PORT, &uc);
    }
    if (err == ESP_OK) {
        err = uart_set_pin(PORT, UART_PIN_NO_CHANGE, RX_GPIO, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    }
    if (err == ESP_OK) {
        err = uart_set_rx_full_threshold(PORT, RX_FULL_THRESH);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "UART%d: %s - no panel link", PORT, esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "panel link ready: UART%d RX GPIO%d at %d baud, TX GPIO%d an input until the panel speaks; internal "
                  "RAM %u bytes for the driver",
             PORT, RX_GPIO, CONFIG_HUB_PANEL_BAUD, TX_GPIO,
             (unsigned)(free_before - heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));

    const hub_panel_io_t io = {io_connect_tx, io_release_tx, io_rx_off, io_rx_on,  io_write,
                               io_read,       io_answer,     io_levels, io_hello_ack, now_ms,
                               NULL};
    hub_panel_core_init(s.core, &io);
    s.running = true;
    uint32_t t_stats = now_ms(NULL);
    for (;;) {
        hub_panel_core_poll(s.core);
        s.wakes++;
        const uint32_t now = now_ms(NULL);
        if (now - t_stats >= STATS_EVERY_MS) {
            t_stats = now;
            if (s.core->session) {
                log_stats();
            }
            ESP_LOGI(TAG, "wakes %lu in %lu s", (unsigned long)s.wakes, (unsigned long)(STATS_EVERY_MS / 1000));
            s.wakes = 0;
        }
        /* Sleep until bytes arrive (the driver's event) or the core's next deadline, never more than 1 s. A timeout of
         * N ticks ends at the N-th tick interrupt, after N-1 to N ms (esp_timer is not aligned to the tick), so one tick
         * more: the task wakes at or after the deadline, under 2 ms late, once per deadline, and never spins. One poll
         * reads everything the ring holds, so the queued events only wake the task: FIFO overflow and ring full need
         * nothing of their own, the core's flood rule stays the judge (fwrefactor's review of a08ad03f). */
        const uint32_t wait = hub_panel_core_wait_ms(s.core, now_ms(NULL), IDLE_WAIT_MAX_MS);
        const TickType_t ticks = pdMS_TO_TICKS(wait) + 1;
        uart_event_t ev;
        if (xQueueReceive(s.events, &ev, ticks) == pdTRUE) {
            while (xQueueReceive(s.events, &ev, 0) == pdTRUE) {
            }
        }
    }
}

esp_err_t hub_panel_start(void)
{
    const size_t free_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    s.core = alloc_psram(sizeof *s.core);
    s.answer = alloc_psram(ANSWER_BUF);
    s.snap = alloc_psram(sizeof *s.snap);
    s.audio = alloc_psram(sizeof *s.audio);
    s.profile = alloc_psram(sizeof *s.profile);
    if (s.core == NULL || s.answer == NULL || s.snap == NULL || s.audio == NULL || s.profile == NULL) {
        ESP_LOGE(TAG, "no PSRAM for the panel link");
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCoreWithCaps(panel_task, "hub_panel", TASK_STACK, NULL, TASK_PRIORITY, NULL, TASK_CORE,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the panel link's task");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "internal RAM %u bytes for the task", (unsigned)(free_before - heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    return ESP_OK;
}

bool hub_panel_get_stats(hub_panel_stats_t *out)
{
    if (!s.running) {
        return false;
    }
    *out = s.core->stats;
    return true;
}

#elif CONFIG_HUB_PANEL_WIRETEST

#include "panel_wire_esp.h"

esp_err_t hub_panel_start(void)
{
    const panel_wire_esp_cfg_t cfg = {
        .uart_port = CONFIG_BOARD_PANEL_UART_PORT,
        .tx_gpio = CONFIG_BOARD_PANEL_TX_GPIO,
        .rx_gpio = CONFIG_BOARD_PANEL_RX_GPIO,
        .mode = PANEL_WIRE_FOLLOWER,
        .seconds = 600, /* the panel's side decides */
        .gap_ms = CONFIG_HUB_PANEL_WIRETEST_GAP_MS,
        .priority = 2,
    };
    ESP_LOGW(TAG, "bench image: the panel wire test instead of the panel link");
    return panel_wire_esp_start(&cfg);
}

bool hub_panel_get_stats(hub_panel_stats_t *out)
{
    return false;
}

#else

esp_err_t hub_panel_start(void)
{
    return ESP_OK;
}

bool hub_panel_get_stats(hub_panel_stats_t *out)
{
    return false;
}

#endif
