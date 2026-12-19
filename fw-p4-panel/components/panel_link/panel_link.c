/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * panel_link: see include/panel_link.h. The rules are panel_link_core's; this file gives them link_uart, a lock, a task and
 * the store.
 *
 * Two tasks, both on core 0 (LVGL has core 1 to itself): link_uart's, above everything else on this board, which only
 * feeds the decoder and hands frames to the core (a piece is a memcpy); and this file's, which sends what the core says
 * is due and does the parsing, so a 31 KB status never holds the link's lock. The core's lock is never held while the
 * link's is taken: the core fills an outbox and the task sends it after letting go.
 */
#include "panel_link.h"

#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "link_uart.h"
#include "panel_link_core.h"
#include "panel_store.h"
#include "sdkconfig.h"

static const char *TAG = "panel_link";

#define ANSWER_BUF      (40 * 1024) /* any status (31 KB at most, docs/link-protocol.md) and its envelope, with room */
#define RX_RING         4096        /* 20 ms at 2 Mbaud while LVGL holds the core: docs/link-protocol.md "UARTs" */
#define RX_FULL_THRESH  64          /* 320 us at 2 Mbaud before the FIFO overflows */
#define LINK_PRIORITY   6           /* above LVGL's (CONFIG_HUB_UI_TASK_PRIORITY, 1..4) */
#define TASK_PRIORITY   5           /* the parse: above LVGL too, but on the other core */
#define TASK_CORE       0
#define TASK_STACK      8192        /* panel_model's nested readers, as the demo task */
#define TICK_MS         10
#define WAIT_EXTRA_MS   200         /* the core fails an action at PANEL_LINK_ACTION_MS; this only guards a stuck task */
#define STATS_EVERY_MS  60000u

static struct {
    link_uart_t lu;
    panel_link_core_t *core;
    char *buf;
    SemaphoreHandle_t lock;
    StaticSemaphore_t lock_buf;
    TaskHandle_t task;
    /* The one action whose result LVGL waits for. */
    SemaphoreHandle_t done;
    StaticSemaphore_t done_buf;
    volatile uint32_t wait_ticket;
    bool wait_ok;
    char wait_err[96];
    /* The last meters shown, put back after a status (which carries older ones). */
    bool have_levels;
    link_panel_levels_t levels;
    /* The meters wait for the hub's presentation time T before they show (panel_link_core.h): the last status's T. */
    panel_levels_delay_t *delay;
    uint32_t delay_ms;
    bool running;
} s;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* ---- link_uart's task ---- */

static void on_frame(void *ctx, const link_header_t *hdr, const uint8_t *payload, size_t len)
{
    xSemaphoreTake(s.lock, portMAX_DELAY);
    panel_link_core_frame(s.core, hdr, payload, len, now_ms());
    const bool wake = s.core->complete || s.core->lost || hdr->type == LINK_MSG_PANEL_LEVELS ||
                      hdr->type == LINK_MSG_HELLO_ACK;
    xSemaphoreGive(s.lock);
    if (hdr->type == LINK_MSG_HELLO_ACK && hdr->proto_ver != LINK_PROTO_VERSION) {
        ESP_LOGE(TAG, "the hub speaks link protocol %u, this panel %u: update one of them", (unsigned)hdr->proto_ver,
                 (unsigned)LINK_PROTO_VERSION);
    }
    if (wake) {
        xTaskNotifyGive(s.task);
    }
}

static void on_event(void *ctx, uint32_t actions)
{
    xSemaphoreTake(s.lock, portMAX_DELAY);
    panel_link_core_event(s.core, actions);
    xSemaphoreGive(s.lock);
    if (actions & LINK_ACT_LINK_UP) {
        ESP_LOGI(TAG, "hub heard");
    }
    if (actions & LINK_ACT_LINK_DOWN) {
        ESP_LOGW(TAG, "hub silent for %u ms: hub not answering, the hello again", (unsigned)LINK_DOWN_TIMEOUT_MS);
    }
    xTaskNotifyGive(s.task);
}

/* ---- this file's task ---- */

static void publish_status(const panel_link_result_t *r)
{
    panel_copy_t *back = panel_store_back();
    const panel_answer_t a = panel_model_status(back, r->text, r->len, panel_store_now_ms());
    if (a != PANEL_ANSWER_OK) {
        ESP_LOGW(TAG, "status not taken (%d, %u bytes)", (int)a, (unsigned)r->len);
        return;
    }
    /* T as the hub plays it now (status.presentation); 0 when T is off: the meters do not wait. */
    const uint32_t t = panel_model_presentation_ms(back);
    if (t != s.delay_ms) {
        ESP_LOGI(TAG, "meters shown %lu ms after the hub measured them (the presentation time)", (unsigned long)t);
        s.delay_ms = t;
    }
    if (s.have_levels) {
        panel_model_levels(back, &s.levels);
    }
    panel_store_publish(NULL);
}

static void publish_info(const panel_link_result_t *r)
{
    panel_copy_t *back = panel_store_back();
    const panel_answer_t a = panel_model_info(back, r->text, r->len);
    if (a != PANEL_ANSWER_OK) {
        ESP_LOGW(TAG, "info not taken (%d)", (int)a);
        return;
    }
    panel_store_publish(NULL);
    ESP_LOGI(TAG, "hub %s, firmware %s", back->i.hub_id, back->i.firmware);
}

static void publish_listeners(const panel_link_result_t *r)
{
    panel_copy_t *back = panel_store_back();
    if (panel_model_listeners(back, r->text, r->len) != PANEL_ANSWER_OK) {
        return; /* a hub without listener reports says so in its answer: nothing to show */
    }
    panel_store_publish(NULL);
}

static void action_done(const panel_link_result_t *r)
{
    char err[sizeof s.wait_err];
    bool ok;
    if (r->ok) {
        ok = panel_model_action_result(r->text, r->len, err, sizeof err);
    } else {
        ok = false;
        snprintf(err, sizeof err, PANEL_LINK_NO_ANSWER);
    }
    if (!ok) {
        ESP_LOGW(TAG, "action %lu: %s", (unsigned long)r->ticket, err);
    }
    if (r->ticket == s.wait_ticket) {
        s.wait_ok = ok;
        memcpy(s.wait_err, err, sizeof err);
        s.wait_ticket = 0;
        xSemaphoreGive(s.done);
    }
}

static void handle(const panel_link_result_t *r)
{
    switch (r->kind) {
        case PANEL_LINK_STATUS:
            if (r->ok) {
                publish_status(r);
            }
            break;
        case PANEL_LINK_INFO:
            if (r->ok) {
                publish_info(r);
            }
            break;
        case PANEL_LINK_LISTENERS:
            if (r->ok) {
                publish_listeners(r);
            }
            break;
        default:
            action_done(r);
            break;
    }
}

static void put_levels(void)
{
    link_panel_levels_t lv;
    bool stale;
    const uint32_t now = now_ms();
    xSemaphoreTake(s.lock, portMAX_DELAY);
    const bool got = panel_link_core_levels(s.core, now, &lv, &stale);
    xSemaphoreGive(s.lock);
    if (got && stale) {
        panel_levels_delay_reset(s.delay);
        s.have_levels = false;
        ESP_LOGW(TAG, "no meters from the hub for %u ms: they go to the floor", (unsigned)PANEL_LINK_LEVELS_STALE_MS);
        panel_model_levels(panel_store_back(), NULL);
        panel_store_publish(NULL);
        return;
    }
    if (got) {
        panel_levels_delay_push(s.delay, &lv, now);
    }
    /* Shown T after the hub measured them, when the hall, Auracast and the phones play that sound. */
    if (!panel_levels_delay_due(s.delay, now, s.delay_ms, &lv)) {
        return;
    }
    s.levels = lv;
    s.have_levels = true;
    panel_model_levels(panel_store_back(), &s.levels);
    panel_store_publish(NULL);
}

static void log_stats(void)
{
    const panel_link_stats_t *t = &s.core->stats;
    link_rx_stats_t rx;
    uint32_t downs, retx;
    link_uart_get_stats(&s.lu, &rx, &downs, &retx);
    ESP_LOGI(TAG,
             "hub %s; requests status %lu info %lu listeners %lu actions %lu, answers %lu/%lu/%lu/%lu, read timeouts %lu, "
             "replaced %lu, gaps %lu, too long %lu, foreign %lu, actions failed %lu refused %lu, levels %lu (bad %lu), "
             "answer max %lu ms, frames ok %lu, crc %lu, cobs %lu, overflow %lu, links down %lu",
             s.core->hub_known ? "known" : "not answering", (unsigned long)t->requests[PANEL_LINK_STATUS],
             (unsigned long)t->requests[PANEL_LINK_INFO], (unsigned long)t->requests[PANEL_LINK_LISTENERS],
             (unsigned long)t->requests[PANEL_LINK_ACTION], (unsigned long)t->answers[PANEL_LINK_STATUS],
             (unsigned long)t->answers[PANEL_LINK_INFO], (unsigned long)t->answers[PANEL_LINK_LISTENERS],
             (unsigned long)t->answers[PANEL_LINK_ACTION], (unsigned long)t->read_timeouts,
             (unsigned long)t->replaced, (unsigned long)t->gaps, (unsigned long)t->too_long,
             (unsigned long)t->foreign_pieces, (unsigned long)t->actions_failed, (unsigned long)t->actions_refused,
             (unsigned long)t->levels, (unsigned long)t->levels_bad, (unsigned long)t->answer_ms_max,
             (unsigned long)rx.frames_ok, (unsigned long)rx.err_crc, (unsigned long)rx.err_cobs,
             (unsigned long)rx.err_overflow, (unsigned long)downs);
}

static void link_task(void *arg)
{
    bool was_known = false;
    uint32_t t_stats = now_ms();
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(TICK_MS));
        for (int guard = 0; guard < 8; guard++) {
            panel_link_result_t r;
            panel_link_out_t out[2];
            xSemaphoreTake(s.lock, portMAX_DELAY);
            const bool got = panel_link_core_tick(s.core, now_ms(), &r);
            const unsigned n = s.core->out_n;
            memcpy(out, s.core->out, n * sizeof out[0]);
            const bool known = s.core->hub_known;
            xSemaphoreGive(s.lock);
            for (unsigned i = 0; i < n; i++) {
                if (link_uart_send(&s.lu, out[i].type, out[i].payload, out[i].len) < 0) {
                    ESP_LOGW(TAG, "frame 0x%02x not sent", (unsigned)out[i].type);
                }
            }
            if (known != was_known) {
                was_known = known;
                if (known) {
                    ESP_LOGI(TAG, "hub answered the hello: firmware %.*s, chip v%u.%u",
                             (int)sizeof s.core->hub.fw_version, s.core->hub.fw_version,
                             (unsigned)s.core->hub.chip_rev_major, (unsigned)s.core->hub.chip_rev_minor);
                }
            }
            if (!got) {
                break;
            }
            handle(&r); /* the answer stays valid until the next tick: the core takes no piece while nothing is out */
        }
        put_levels();
        const uint32_t now = now_ms();
        if (now - t_stats >= STATS_EVERY_MS) {
            t_stats = now;
            log_stats();
        }
    }
}

/* ---- the API ---- */

esp_err_t panel_link_start(void)
{
    s.core = heap_caps_calloc(1, sizeof *s.core, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s.buf = heap_caps_malloc(ANSWER_BUF, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s.delay = heap_caps_calloc(1, sizeof *s.delay, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s.core == NULL || s.buf == NULL || s.delay == NULL) {
        ESP_LOGE(TAG, "no PSRAM for the link");
        return ESP_ERR_NO_MEM;
    }
    s.lock = xSemaphoreCreateMutexStatic(&s.lock_buf);
    s.done = xSemaphoreCreateBinaryStatic(&s.done_buf);

    link_hello_t hello = {.proto_ver = LINK_PROTO_VERSION};
    const esp_app_desc_t *d = esp_app_get_description();
    size_t ver_len = strnlen(d->version, sizeof d->version); /* the field is shorter: the end is cut, hello is zeroed */
    if (ver_len > sizeof hello.fw_version - 1u) {
        ver_len = sizeof hello.fw_version - 1u;
    }
    memcpy(hello.fw_version, d->version, ver_len);
    for (int i = 0; i < 8; i++) { /* the version's first eight hex digits, as hub_panel reads its own; else 0 */
        const char ch = d->version[i];
        const int v = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
        if (v < 0) {
            hello.git_hash = 0;
            break;
        }
        hello.git_hash = (hello.git_hash << 4) | (uint32_t)v;
    }
    panel_link_core_init(s.core, s.buf, ANSWER_BUF, &hello, now_ms());

    /* The task first (it waits for a notification or 10 ms), so link_uart's callbacks always have someone to wake. */
    if (xTaskCreatePinnedToCore(link_task, "panel_link", TASK_STACK, NULL, TASK_PRIORITY, &s.task, TASK_CORE) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the link's task");
        return ESP_ERR_NO_MEM;
    }
    const size_t free_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const link_uart_cfg_t cfg = {
        .port = (uart_port_t)CONFIG_PANEL_LINK_UART_PORT,
        .tx_gpio = CONFIG_PANEL_LINK_TX_GPIO,
        .rx_gpio = CONFIG_PANEL_LINK_RX_GPIO,
        .baud = CONFIG_PANEL_LINK_BAUD,
        .role = LINK_SESSION_MASTER,
        .on_frame = on_frame,
        .on_event = on_event,
        .task_name = "panel_uart",
        .core = TASK_CORE,
        .priority = LINK_PRIORITY,
        .rx_ring = RX_RING,
        .tx_ring = LINK_UART_NO_TX_RING,
        .rx_full_thresh = RX_FULL_THRESH,
    };
    const esp_err_t err = link_uart_start(&s.lu, &cfg);
    if (err != ESP_OK) {
        return err;
    }
    s.running = true;
    ESP_LOGI(TAG, "UART%d TX GPIO%d RX GPIO%d at %d baud; internal RAM for the UART %u bytes", CONFIG_PANEL_LINK_UART_PORT,
             CONFIG_PANEL_LINK_TX_GPIO, CONFIG_PANEL_LINK_RX_GPIO, CONFIG_PANEL_LINK_BAUD,
             (unsigned)(free_before - heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    return ESP_OK;
}

bool panel_link_send(const panel_action_t *act, bool wait, char *err, size_t err_len)
{
    char line[PANEL_ACTION_LINE_MAX];
    const size_t n = panel_action_line(act, line, sizeof line);
    if (!s.running || n == 0) {
        if (err != NULL && err_len > 0) {
            snprintf(err, err_len, "%s", n == 0 ? "not possible from this screen" : PANEL_LINK_NO_ANSWER);
        }
        return false;
    }
    xSemaphoreTake(s.lock, portMAX_DELAY);
    const uint32_t ticket = panel_link_core_action(s.core, line, n, now_ms());
    if (ticket != 0 && wait) {
        (void)xSemaphoreTake(s.done, 0); /* a give for a waiter that gave up */
        s.wait_ticket = ticket;
    }
    xSemaphoreGive(s.lock);
    ESP_LOGI(TAG, "action %lu: %s", (unsigned long)ticket, line);
    if (ticket == 0) {
        if (err != NULL && err_len > 0) {
            snprintf(err, err_len, PANEL_LINK_NO_ANSWER);
        }
        return false;
    }
    xTaskNotifyGive(s.task);
    if (!wait) {
        return true; /* the result is the next status */
    }
    if (xSemaphoreTake(s.done, pdMS_TO_TICKS(PANEL_LINK_ACTION_MS + WAIT_EXTRA_MS)) != pdTRUE) {
        s.wait_ticket = 0;
        if (err != NULL && err_len > 0) {
            snprintf(err, err_len, PANEL_LINK_NO_ANSWER);
        }
        return false;
    }
    if (!s.wait_ok && err != NULL && err_len > 0) {
        snprintf(err, err_len, "%s", s.wait_err);
    }
    return s.wait_ok;
}

void panel_link_want_listeners(void)
{
    if (!s.running) {
        return;
    }
    xSemaphoreTake(s.lock, portMAX_DELAY);
    panel_link_core_want_listeners(s.core, now_ms());
    xSemaphoreGive(s.lock);
}
