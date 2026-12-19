/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * mon_app — fw-s31-monitor application: starts the monitor (and optional local listening),
 * answers the P4 over the control link (HELLO -> HELLO_ACK with role MONITOR) and every
 * CONFIG_AURACAST_MON_REPORT_PERIOD_S prints the broadcast table and sends one MONITOR_REPORT per
 * broadcast.
 */
#include "mon_app.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_chip_info.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board.h"
#include "link_proto.h"
#include "link_uart.h"
#include "monitor.h"
#if CONFIG_AURACAST_MON_LOCAL_AUDIO
#include "mon_audio.h"
#endif

static const char *TAG = "mon";

static link_uart_t s_link;
static mon_bcast_t s_snap[MON_MAX_BROADCASTS];

/* ------------------------------------------------------------------------- */
/* Monitor callbacks (stack task: forward only)                               */
/* ------------------------------------------------------------------------- */

#if CONFIG_AURACAST_MON_LOCAL_AUDIO
static void on_stream_started(uint32_t hz, uint32_t us, uint16_t octets, void *ctx)
{
    mon_audio_stream_started(hz, us, octets);
}

static void on_stream_stopped(void *ctx)
{
    mon_audio_stream_stopped();
}

static void on_sdu(uint8_t bis_slot, const uint8_t *data, uint16_t len, bool valid, void *ctx)
{
    if (bis_slot == 0) {
        mon_audio_push_sdu(data, len, valid);
    }
}
#endif

/* ------------------------------------------------------------------------- */
/* Control link                                                               */
/* ------------------------------------------------------------------------- */

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strnlen(src, cap - 1) : 0;
    if (n) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

static void send_hello_ack(void)
{
    link_hello_ack_t m = {0};
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    m.proto_ver = LINK_PROTO_VERSION;
    m.board_role = LINK_ROLE_MONITOR;
    m.slot_count = 0;
    m.chip_rev_major = (uint8_t)(chip.revision / 100);
    m.chip_rev_minor = (uint8_t)(chip.revision % 100);
    mon_get_address(m.bd_addr);
    copy_str(m.fw_version, sizeof m.fw_version, esp_app_get_description()->version);
    m.git_hash = 0;

    uint8_t buf[LINK_HELLO_ACK_SIZE];
    int n = link_pack_hello_ack(&m, buf, sizeof buf);
    if (n > 0) {
        link_uart_send(&s_link, LINK_MSG_HELLO_ACK, buf, (size_t)n);
    }
}

static void send_reports(size_t n)
{
    for (size_t i = 0; i < n; i++) {
        const mon_bcast_t *b = &s_snap[i];
        link_monitor_report_t r = {
            .broadcast_id = b->broadcast_id,
            .rssi_dbm = b->rssi_dbm,
            .window_ms = b->win_ms,
            .recv = b->win.recv,
            .lost = b->win.lost,
            .err = b->win.err,
            .sync_losses = b->sync_losses,
            .bis_count = b->bis_count,
        };
        copy_str(r.name, sizeof r.name, b->name);
        uint8_t buf[LINK_MONITOR_REPORT_SIZE];
        int len = link_pack_monitor_report(&r, buf, sizeof buf);
        if (len > 0) {
            link_uart_send(&s_link, LINK_MSG_MONITOR_REPORT, buf, (size_t)len);
        }
    }
}

static void on_link_frame(void *ctx, const link_header_t *hdr, const uint8_t *p, size_t len)
{
    switch (hdr->type) {
        case LINK_MSG_HELLO:
            send_hello_ack();
            return;
        case LINK_MSG_GET_STATUS: {
            size_t n = mon_snapshot(s_snap, MON_MAX_BROADCASTS, NULL, NULL, NULL);
            send_reports(n);
            return;
        }
        default:
            /* The monitor takes no configuration over the link (yet). */
            if (hdr->flags & LINK_FLAG_ACK_REQUESTED) {
                link_uart_send_ack(&s_link, hdr, LINK_ACK_UNSUPPORTED);
            }
            return;
    }
}

static void on_link_event(void *ctx, uint32_t act)
{
    if (act & LINK_ACT_LINK_UP) {
        ESP_LOGI(TAG, "P4 link up");
    }
    if (act & LINK_ACT_LINK_DOWN) {
        ESP_LOGW(TAG, "P4 link down (monitoring continues)");
    }
}

/* ------------------------------------------------------------------------- */
/* Console table                                                              */
/* ------------------------------------------------------------------------- */

static void print_table(size_t n, int cur, mon_state_t st, uint32_t elapsed_ms)
{
    if (cur >= 0) {
        ESP_LOGI(TAG, "state %s on \"%s\" (%" PRIu32 "/%d s)", mon_state_name(st), s_snap[cur].name, elapsed_ms / 1000,
                 CONFIG_AURACAST_MON_DWELL_S);
    } else {
        ESP_LOGI(TAG, "state %s, %u broadcast(s) known", mon_state_name(st), (unsigned)n);
    }
    if (n == 0) {
        return;
    }
    ESP_LOGI(TAG, "   name                              id      rssi  win_s   recv   lost  loss%%   err bis  syncloss  total_lost/recv");
    for (size_t i = 0; i < n; i++) {
        const mon_bcast_t *b = &s_snap[i];
        uint32_t loss_milli = b->win.recv ? (uint32_t)((uint64_t)b->win.lost * 100000u / b->win.recv) : 0;
        ESP_LOGI(TAG, "%c  %-32s  %06" PRIX32 "  %4d  %5" PRIu32 ".%01" PRIu32 " %6" PRIu32 " %6" PRIu32
                      "  %2" PRIu32 ".%03" PRIu32 " %5" PRIu32 "  %u  %6u    %" PRIu32 "/%" PRIu32 "%s",
                 (int)i == cur ? '*' : ' ', b->name, b->broadcast_id, b->rssi_dbm == MON_RSSI_UNKNOWN ? 0 : b->rssi_dbm,
                 b->win_ms / 1000, (b->win_ms % 1000) / 100, b->win.recv, b->win.lost, loss_milli / 1000,
                 loss_milli % 1000, b->win.err, b->bis_count, b->sync_losses, b->total.lost, b->total.recv,
                 b->encrypted ? "  (encrypted)" : "");
        if ((int)i == cur && b->bis_count > 1) {
            for (uint8_t k = 0; k < b->bis_count && k < MON_MAX_BIS; k++) {
                ESP_LOGI(TAG, "      BIS slot %u: recv %" PRIu32 " lost %" PRIu32 " err %" PRIu32, k,
                         b->win_bis[k].recv, b->win_bis[k].lost, b->win_bis[k].err);
            }
        }
    }
#if CONFIG_AURACAST_MON_LOCAL_AUDIO
    mon_audio_stats_t as;
    mon_audio_get_stats(&as);
    ESP_LOGI(TAG, "speaker: played %" PRIu32 " concealed %" PRIu32 " dropped %" PRIu32 " underruns %" PRIu32
                  " dec_err %" PRIu32,
             as.frames_played, as.frames_concealed, as.frames_dropped, as.underruns, as.decode_errors);
#endif
}

/* ------------------------------------------------------------------------- */

void mon_app_run(void)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    ESP_LOGI(TAG, "fw-s31-monitor %s (ESP-IDF %s)", desc->version, desc->idf_ver);

#if CONFIG_AURACAST_MON_LOCAL_AUDIO
    if (mon_audio_init(CONFIG_AURACAST_MON_VOLUME) != ESP_OK) {
        ESP_LOGW(TAG, "local speaker unavailable; monitoring only");
    }
#endif

    mon_cfg_t mc = {
        .name_prefix = CONFIG_AURACAST_MON_NAME_PREFIX,
        .pin_name = CONFIG_AURACAST_MON_PIN_NAME,
        .dwell_s = CONFIG_AURACAST_MON_DWELL_S,
#if CONFIG_AURACAST_MON_LOCAL_AUDIO
        .on_stream_started = on_stream_started,
        .on_stream_stopped = on_stream_stopped,
        .on_sdu = on_sdu,
#endif
        .ctx = NULL,
    };
    ESP_ERROR_CHECK(mon_start(&mc));

    const link_uart_cfg_t lc = {
        .port = BOARD_LINK_UART,
        .tx_gpio = BOARD_LINK_TX,
        .rx_gpio = BOARD_LINK_RX,
        .baud = LINK_UART_DEFAULT_BAUD,
        .role = LINK_SESSION_SLAVE,
        .on_frame = on_link_frame,
        .on_event = on_link_event,
        .task_name = "link",
        .core = 0,
        .priority = 10,
    };
    ESP_ERROR_CHECK(link_uart_start(&s_link, &lc));

    /* Rollback is confirm-by-app: Bluetooth and the link came up, so this image is good. */
    esp_ota_mark_app_valid_cancel_rollback();

    esp_task_wdt_add(NULL);
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        for (int s = 0; s < CONFIG_AURACAST_MON_REPORT_PERIOD_S; s++) {
            vTaskDelayUntil(&last, pdMS_TO_TICKS(1000));
            esp_task_wdt_reset();
        }
        int cur;
        mon_state_t st;
        uint32_t elapsed;
        size_t n = mon_snapshot(s_snap, MON_MAX_BROADCASTS, &cur, &st, &elapsed);
        print_table(n, cur, st, elapsed);
        send_reports(n);
    }
}
