/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * NimBLE scan / periodic-sync wrappers for fw-s31-monitor.
 *
 * Adapted from ESP-IDF examples/bluetooth/esp_ble_audio/bap/broadcast_sink/main/nimble/scan.c
 * (SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD, Apache-2.0).
 * NimBLE GAP events are forwarded to the LE Audio stack, which re-delivers them to our
 * esp_ble_audio_init_info_t.gap_cb in its own task.
 */
#include "mon_gap.h"

#include <string.h>

#include "esp_log.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"

#include "esp_ble_audio_common_api.h"

static const char *TAG = "mon_gap";

static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
        case BLE_GAP_EVENT_EXT_DISC:
        case BLE_GAP_EVENT_PERIODIC_SYNC:
        case BLE_GAP_EVENT_PERIODIC_REPORT:
        case BLE_GAP_EVENT_PERIODIC_SYNC_LOST:
            esp_ble_audio_gap_app_post_event(event->type, event);
            break;
        default:
            break;
    }
    return 0;
}

int mon_gap_scan_start(void)
{
    struct ble_gap_disc_params params = {0};
    uint8_t own_addr_type;

    int err = ble_hs_id_infer_auto(0, &own_addr_type);
    if (err) {
        ESP_LOGE(TAG, "own address type: %d", err);
        return err;
    }
    params.passive = 1;
    params.itvl = MON_SCAN_INTERVAL;
    params.window = MON_SCAN_WINDOW;
    params.filter_duplicates = 0; /* we want every report: RSSI tracking */

    err = ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &params, gap_event_cb, NULL);
    if (err == BLE_HS_EALREADY) {
        return 0;
    }
    if (err) {
        ESP_LOGE(TAG, "scan start failed: %d", err);
    }
    return err;
}

int mon_gap_scan_stop(void)
{
    int err = ble_gap_disc_cancel();
    return err == BLE_HS_EALREADY ? 0 : err;
}

int mon_gap_pa_sync_create(uint8_t addr_type, const uint8_t addr[6], uint8_t sid)
{
    struct ble_gap_periodic_sync_params params = {0};
    ble_addr_t sync_addr = {0};

    sync_addr.type = addr_type;
    memcpy(sync_addr.val, addr, sizeof sync_addr.val);
    params.skip = MON_PA_SYNC_SKIP;
    params.sync_timeout = MON_PA_SYNC_TIMEOUT;

    return ble_gap_periodic_adv_sync_create(&sync_addr, sid, &params, gap_event_cb, NULL);
}

int mon_gap_pa_sync_cancel(void)
{
    return ble_gap_periodic_adv_sync_create_cancel();
}

int mon_gap_pa_sync_terminate(uint16_t sync_handle)
{
    return ble_gap_periodic_adv_sync_terminate(sync_handle);
}
