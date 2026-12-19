/*
 * SPDX-FileCopyrightText: 2021-2022 Nordic Semiconductor ASA
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Auracast monitor: scan table, one-at-a-time PA/BIG sync, per-broadcast SDU counters.
 *
 * Flow is adapted from ESP-IDF examples/bluetooth/esp_ble_audio/bap/broadcast_sink/main/main.c
 * (SPDX-FileCopyrightText: 2021-2022 Nordic Semiconductor ASA, 2026 Espressif Systems; Apache-2.0),
 * without the Broadcast Assistant (BASS) path: the monitor picks sources itself.
 *
 *   SCANNING --(candidate seen)--> PA_SYNCING --(PA synced, sink created)--> PA_SYNCED
 *   PA_SYNCED --(BASE + BIGInfo: sink_sync all BIS)--> STREAMING --(dwell timer)--> STOPPING
 *   STOPPING --(sink stopped -> delete -> PA terminate -> PA lost)--> SCANNING (next candidate)
 * Any unexpected loss goes straight back to SCANNING and is counted as a sync loss.
 */
#include "monitor.h"

#include <inttypes.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"

#include "esp_ble_audio_lc3_defs.h"
#include "esp_ble_audio_bap_api.h"
#include "esp_ble_audio_pacs_api.h"
#include "esp_ble_audio_codec_api.h"
#include "esp_ble_audio_common_api.h"

#include "auracast_meta.h"
#include "mon_gap.h"

static const char *TAG = "monitor";

#define PA_HANDLE_NONE      0xFFFFu
#define PA_ATTEMPT_MS       5000   /* give up on a PA sync that does not establish */
#define BIG_WAIT_MS         10000  /* BASE + BIGInfo + BIS sync must complete within this */
#define STOP_WAIT_MS        3000
#define STALE_MS            300000 /* forget broadcasts not heard for 5 minutes */
#define UUID_BROADCAST_AUDIO 0x1852u
#define UUID_PBA             0x1856u

typedef struct {
    esp_ble_audio_bap_stream_t stream;
    uint8_t slot;
} mon_stream_t;

static struct {
    mon_cfg_t cfg;
    char prefix[MON_NAME_MAX + 1];
    char pin[MON_NAME_MAX + 1];
    uint32_t dwell_ms;

    portMUX_TYPE lock;
    mon_bcast_t tab[MON_MAX_BROADCASTS];

    mon_state_t state;
    int cur;                 /* index into tab, -1 = none */
    int last;                /* last monitored index (round robin) */
    uint16_t sync_handle;
    esp_ble_audio_bap_broadcast_sink_t *sink;
    bool base_received;
    uint32_t base_bits;
    uint8_t n_streams;
    uint8_t n_started;
    uint32_t win_start_ms;
    bool scanning;

    struct k_work_delayable timer;
    mon_stream_t streams[MON_MAX_BIS];
    esp_ble_audio_bap_stream_t *streams_p[MON_MAX_BIS];

    SemaphoreHandle_t sync_sem;
    uint8_t addr_lsb[6];
} m;

/* LC3 sink capability wide enough for every BAP broadcast preset we may meet. */
static uint8_t s_cap_data[] = ESP_BLE_AUDIO_CODEC_CAP_LC3_DATA(
    ESP_BLE_AUDIO_CODEC_CAP_FREQ_16KHZ | ESP_BLE_AUDIO_CODEC_CAP_FREQ_24KHZ | ESP_BLE_AUDIO_CODEC_CAP_FREQ_32KHZ |
        ESP_BLE_AUDIO_CODEC_CAP_FREQ_48KHZ,
    ESP_BLE_AUDIO_CODEC_CAP_DURATION_7_5 | ESP_BLE_AUDIO_CODEC_CAP_DURATION_10,
    ESP_BLE_AUDIO_CODEC_CAP_CHAN_COUNT_SUPPORT(1), 26, 155, 1);
static uint8_t s_cap_meta[] = ESP_BLE_AUDIO_CODEC_CAP_LC3_META(ESP_BLE_AUDIO_CONTEXT_TYPE_MEDIA |
                                                                ESP_BLE_AUDIO_CONTEXT_TYPE_UNSPECIFIED);
static const esp_ble_audio_codec_cap_t s_codec_cap = ESP_BLE_AUDIO_CODEC_CAP_LC3(s_cap_data, s_cap_meta);
static esp_ble_audio_pacs_cap_t s_pacs_cap = {.codec_cap = &s_codec_cap};

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

const char *mon_state_name(mon_state_t st)
{
    switch (st) {
        case MON_ST_SCANNING:
            return "SCANNING";
        case MON_ST_PA_SYNCING:
            return "PA_SYNCING";
        case MON_ST_PA_SYNCED:
            return "PA_SYNCED";
        case MON_ST_STREAMING:
            return "STREAMING";
        case MON_ST_STOPPING:
            return "STOPPING";
    }
    return "?";
}

/* ------------------------------------------------------------------------- */
/* Table                                                                      */
/* ------------------------------------------------------------------------- */

static int find_entry(uint32_t id, const uint8_t addr[6])
{
    for (int i = 0; i < MON_MAX_BROADCASTS; i++) {
        if (m.tab[i].used && m.tab[i].broadcast_id == id && memcmp(m.tab[i].addr, addr, 6) == 0) {
            return i;
        }
    }
    return -1;
}

static int alloc_entry(uint32_t t)
{
    int oldest = -1;
    for (int i = 0; i < MON_MAX_BROADCASTS; i++) {
        if (!m.tab[i].used) {
            return i;
        }
        if (i != m.cur && (oldest < 0 || m.tab[i].last_seen_ms < m.tab[oldest].last_seen_ms)) {
            oldest = i;
        }
    }
    /* Table full: recycle the stalest entry that is not being monitored. */
    if (oldest >= 0 && t - m.tab[oldest].last_seen_ms > STALE_MS) {
        return oldest;
    }
    return -1;
}

static void rssi_update(mon_bcast_t *b, int8_t rssi)
{
    if (rssi == MON_RSSI_UNKNOWN) {
        return;
    }
    if (b->rssi_dbm == MON_RSSI_UNKNOWN) {
        b->rssi_dbm = rssi;
    } else {
        /* EMA with alpha 1/8 */
        b->rssi_dbm = (int8_t)((b->rssi_dbm * 7 + rssi) / 8);
    }
}

static bool name_matches(const mon_bcast_t *b)
{
    if (m.pin[0]) {
        return strcmp(b->name, m.pin) == 0;
    }
    return strncmp(b->name, m.prefix, strlen(m.prefix)) == 0;
}

/* ------------------------------------------------------------------------- */
/* Windows / counters                                                         */
/* ------------------------------------------------------------------------- */

static void window_begin(void)
{
    m.win_start_ms = now_ms();
    if (m.cur < 0) {
        return;
    }
    mon_bcast_t *b = &m.tab[m.cur];
    taskENTER_CRITICAL(&m.lock);
    memset(&b->win, 0, sizeof b->win);
    memset(b->win_bis, 0, sizeof b->win_bis);
    b->win_ms = 0;
    b->bis_count = m.n_streams;
    taskEXIT_CRITICAL(&m.lock);
}

static void window_close(void)
{
    if (m.cur < 0 || m.state != MON_ST_STREAMING) {
        return;
    }
    mon_bcast_t *b = &m.tab[m.cur];
    taskENTER_CRITICAL(&m.lock);
    b->win_ms = now_ms() - m.win_start_ms;
    b->windows++;
    taskEXIT_CRITICAL(&m.lock);
    ESP_LOGI(TAG, "window closed: \"%s\" %" PRIu32 " ms, recv %" PRIu32 " lost %" PRIu32 " err %" PRIu32, b->name,
             b->win_ms, b->win.recv, b->win.lost, b->win.err);
}

/* ------------------------------------------------------------------------- */
/* State machine helpers (stack task context)                                 */
/* ------------------------------------------------------------------------- */

static void timer_arm(uint32_t ms)
{
    k_work_reschedule(&m.timer, K_MSEC(ms));
}

static void scan_ensure(void)
{
    if (!m.scanning && mon_gap_scan_start() == 0) {
        m.scanning = true;
    }
}

static void scan_stop(void)
{
    if (m.scanning) {
        mon_gap_scan_stop();
        m.scanning = false;
    }
}

static void back_to_scanning(void)
{
    k_work_cancel_delayable(&m.timer);
    m.state = MON_ST_SCANNING;
    if (m.cur >= 0) {
        m.last = m.cur;
    }
    m.cur = -1;
    m.sync_handle = PA_HANDLE_NONE;
    m.base_received = false;
    m.base_bits = 0;
    m.n_streams = 0;
    m.n_started = 0;
    scan_ensure();
}

static void start_next_if_idle(void)
{
    if (m.state != MON_ST_SCANNING) {
        return;
    }
    uint32_t t = now_ms();
    for (int k = 1; k <= MON_MAX_BROADCASTS; k++) {
        int i = (m.last + k) % MON_MAX_BROADCASTS;
        mon_bcast_t *b = &m.tab[i];
        if (!b->used || b->encrypted || !name_matches(b) || t - b->last_seen_ms > 5000) {
            continue;
        }
        int err = mon_gap_pa_sync_create(b->addr_type, b->addr, b->sid);
        if (err) {
            ESP_LOGW(TAG, "PA sync create for \"%s\" failed (%d)", b->name, err);
            m.last = i;
            continue;
        }
        m.cur = i;
        m.state = MON_ST_PA_SYNCING;
        timer_arm(PA_ATTEMPT_MS);
        ESP_LOGI(TAG, "syncing to \"%s\" (0x%06" PRIx32 ")", b->name, b->broadcast_id);
        return;
    }
}

/* Tear down whatever exists; the PA-lost event (or the timeout) brings us back to SCANNING. */
static void stop_current(bool count_as_loss)
{
    if (count_as_loss && m.cur >= 0) {
        taskENTER_CRITICAL(&m.lock);
        m.tab[m.cur].sync_losses++;
        taskEXIT_CRITICAL(&m.lock);
    }
    window_close();
    if (m.sink != NULL && m.state == MON_ST_STREAMING &&
        esp_ble_audio_bap_broadcast_sink_stop(m.sink) == ESP_OK) {
        /* sink_stopped_cb continues */
        m.state = MON_ST_STOPPING;
        timer_arm(STOP_WAIT_MS);
        return;
    }
    if (m.sink != NULL) {
        esp_ble_audio_bap_broadcast_sink_delete(m.sink);
        m.sink = NULL;
    }
    if (m.sync_handle != PA_HANDLE_NONE) {
        m.state = MON_ST_STOPPING;
        mon_gap_pa_sync_terminate(m.sync_handle);
        timer_arm(STOP_WAIT_MS);
        return;
    }
    back_to_scanning();
}

static void timer_handler(struct k_work *work)
{
    switch (m.state) {
        case MON_ST_PA_SYNCING:
            ESP_LOGW(TAG, "PA sync not established, next");
            mon_gap_pa_sync_cancel();
            if (m.cur >= 0) {
                m.tab[m.cur].sync_failures++;
            }
            back_to_scanning();
            break;
        case MON_ST_PA_SYNCED:
            ESP_LOGW(TAG, "no BASE/BIGInfo or BIS sync in time, next");
            stop_current(false);
            break;
        case MON_ST_STREAMING:
            if (m.pin[0]) {
                window_close();
                window_begin();
                timer_arm(m.dwell_ms);
            } else {
                stop_current(false);
            }
            break;
        case MON_ST_STOPPING:
            ESP_LOGW(TAG, "stop did not complete, forcing");
            if (m.sink != NULL) {
                esp_ble_audio_bap_broadcast_sink_delete(m.sink);
                m.sink = NULL;
            }
            back_to_scanning();
            break;
        case MON_ST_SCANNING:
            break;
    }
}

/* ------------------------------------------------------------------------- */
/* GAP events (stack task)                                                    */
/* ------------------------------------------------------------------------- */

static void on_ext_scan_recv(const esp_ble_audio_gap_app_event_t *ev)
{
    const struct bt_le_gap_app_event_ext_scan_recv *r = &ev->ext_scan_recv;
    if (r->per_adv_itvl == 0 || r->data == NULL) {
        return; /* no periodic train: not a broadcast source */
    }

    bool have_id = false, enc = false, sq = false, hq = false;
    uint32_t id = 0;
    char name[MON_NAME_MAX + 1] = "";
    am_ltv_iter_t it;
    am_ltv_t ad;
    am_ltv_iter_init(&it, r->data, r->data_len);
    while (am_ltv_iter_next(&it, &ad) == 1) {
        if (ad.type == AM_AD_TYPE_SERVICE_DATA16 && ad.len >= 2) {
            uint16_t uuid = (uint16_t)(ad.val[0] | (ad.val[1] << 8));
            if (uuid == UUID_BROADCAST_AUDIO && ad.len >= 5) {
                id = (uint32_t)ad.val[2] | ((uint32_t)ad.val[3] << 8) | ((uint32_t)ad.val[4] << 16);
                have_id = true;
            } else if (uuid == UUID_PBA && ad.len >= 3) {
                enc = (ad.val[2] & AM_PBA_FEATURE_ENCRYPTED) != 0;
                sq = (ad.val[2] & AM_PBA_FEATURE_SQ) != 0;
                hq = (ad.val[2] & AM_PBA_FEATURE_HQ) != 0;
            }
        } else if (ad.type == AM_AD_TYPE_BROADCAST_NAME) {
            size_t n = ad.len < MON_NAME_MAX ? ad.len : MON_NAME_MAX;
            memcpy(name, ad.val, n);
            name[n] = '\0';
        }
    }
    if (!have_id) {
        return;
    }

    uint32_t t = now_ms();
    taskENTER_CRITICAL(&m.lock);
    int i = find_entry(id, r->addr.val);
    bool is_new = false;
    if (i < 0) {
        i = alloc_entry(t);
        if (i >= 0) {
            memset(&m.tab[i], 0, sizeof m.tab[i]);
            m.tab[i].used = true;
            m.tab[i].broadcast_id = id;
            memcpy(m.tab[i].addr, r->addr.val, 6);
            m.tab[i].rssi_dbm = MON_RSSI_UNKNOWN;
            is_new = true;
        }
    }
    if (i >= 0) {
        mon_bcast_t *b = &m.tab[i];
        b->addr_type = r->addr.type;
        b->sid = r->sid;
        b->encrypted = enc;
        b->sq = sq;
        b->hq = hq;
        b->last_seen_ms = t;
        if (name[0]) {
            memcpy(b->name, name, sizeof b->name);
        }
        rssi_update(b, r->rssi);
    }
    taskEXIT_CRITICAL(&m.lock);

    if (is_new) {
        ESP_LOGI(TAG, "found \"%s\" id 0x%06" PRIx32 " SID %u rssi %d%s", name[0] ? name : "?", id, r->sid, r->rssi,
                 enc ? " (encrypted, skipped)" : "");
    }
    start_next_if_idle();
}

static void on_pa_sync(const esp_ble_audio_gap_app_event_t *ev)
{
    if (m.state != MON_ST_PA_SYNCING) {
        /* A late event after a cancel: terminate a sync we no longer want. */
        if (ev->pa_sync.status == 0) {
            mon_gap_pa_sync_terminate(ev->pa_sync.sync_handle);
        }
        return;
    }
    if (ev->pa_sync.status != 0) {
        ESP_LOGW(TAG, "PA sync failed, status 0x%02x", ev->pa_sync.status);
        if (m.cur >= 0) {
            m.tab[m.cur].sync_failures++;
        }
        back_to_scanning();
        return;
    }
    m.sync_handle = ev->pa_sync.sync_handle;
    scan_stop();

    esp_err_t err = esp_ble_audio_bap_broadcast_sink_create(m.sync_handle, m.tab[m.cur].broadcast_id, &m.sink);
    if (err) {
        ESP_LOGE(TAG, "broadcast sink create failed %d", err);
        m.sink = NULL;
        stop_current(false);
        return;
    }
    m.state = MON_ST_PA_SYNCED;
    timer_arm(BIG_WAIT_MS);
}

static void on_pa_sync_lost(const esp_ble_audio_gap_app_event_t *ev)
{
    if (ev->pa_sync_lost.sync_handle != m.sync_handle) {
        return;
    }
    bool expected = m.state == MON_ST_STOPPING;
    if (!expected) {
        ESP_LOGW(TAG, "PA sync lost, reason 0x%02x", ev->pa_sync_lost.reason);
        if (m.cur >= 0) {
            taskENTER_CRITICAL(&m.lock);
            m.tab[m.cur].sync_losses++;
            taskEXIT_CRITICAL(&m.lock);
        }
        window_close();
    }
    if (m.sink != NULL) {
        esp_ble_audio_bap_broadcast_sink_delete(m.sink);
        m.sink = NULL;
    }
    if (m.cfg.on_stream_stopped) {
        m.cfg.on_stream_stopped(m.cfg.ctx);
    }
    back_to_scanning();
}

static void on_pa_report(const esp_ble_audio_gap_app_event_t *ev)
{
    if (ev->pa_sync_recv.sync_handle != m.sync_handle || m.cur < 0) {
        return;
    }
    taskENTER_CRITICAL(&m.lock);
    rssi_update(&m.tab[m.cur], ev->pa_sync_recv.rssi);
    m.tab[m.cur].last_seen_ms = now_ms();
    taskEXIT_CRITICAL(&m.lock);
}

static void gap_app_cb(esp_ble_audio_gap_app_event_t *ev)
{
    switch (ev->type) {
        case ESP_BLE_AUDIO_GAP_EVENT_EXT_SCAN_RECV:
            on_ext_scan_recv(ev);
            break;
        case ESP_BLE_AUDIO_GAP_EVENT_PA_SYNC:
            on_pa_sync(ev);
            break;
        case ESP_BLE_AUDIO_GAP_EVENT_PA_SYNC_LOST:
            on_pa_sync_lost(ev);
            break;
        case ESP_BLE_AUDIO_GAP_EVENT_PA_SYNC_RECV:
            on_pa_report(ev);
            break;
        default:
            break;
    }
}

/* ------------------------------------------------------------------------- */
/* Broadcast sink + streams (stack task)                                      */
/* ------------------------------------------------------------------------- */

static void base_recv_cb(esp_ble_audio_bap_broadcast_sink_t *sink, const esp_ble_audio_bap_base_t *base,
                         size_t base_size)
{
    if (m.base_received || sink != m.sink) {
        return;
    }
    uint32_t bits = 0;
    if (esp_ble_audio_bap_base_get_bis_indexes(base, &bits) != ESP_OK) {
        return;
    }
    /* Keep the MON_MAX_BIS lowest BIS indexes (bit n = BIS index n). */
    uint32_t keep = 0;
    uint8_t n = 0;
    for (int idx = 1; idx < 32 && n < MON_MAX_BIS; idx++) {
        if (bits & (1u << idx)) {
            keep |= 1u << idx;
            n++;
        }
    }
    m.base_bits = keep;
    m.n_streams = n;
    m.base_received = true;
    ESP_LOGI(TAG, "BASE: BIS mask 0x%08" PRIx32 " (%u used)", bits, n);
}

static void syncable_cb(esp_ble_audio_bap_broadcast_sink_t *sink, const esp_ble_iso_biginfo_t *biginfo)
{
    if (sink != m.sink || m.state != MON_ST_PA_SYNCED || !m.base_received || m.n_started) {
        return;
    }
    if (biginfo->encryption) {
        ESP_LOGW(TAG, "BIG is encrypted, skipping");
        stop_current(false);
        return;
    }
    if (m.base_bits == 0) {
        stop_current(false);
        return;
    }
    static const uint8_t no_code[ESP_BLE_ISO_BROADCAST_CODE_SIZE] = {0};
    m.n_started = 0;
    esp_err_t err = esp_ble_audio_bap_broadcast_sink_sync(m.sink, m.base_bits, m.streams_p, no_code);
    if (err) {
        ESP_LOGE(TAG, "BIS sync failed %d", err);
        stop_current(false);
    }
}

static void sink_stopped_cb(esp_ble_audio_bap_broadcast_sink_t *sink, uint8_t reason)
{
    if (sink != m.sink) {
        return;
    }
    if (m.state == MON_ST_STREAMING) {
        ESP_LOGW(TAG, "BIG sync lost, reason 0x%02x", reason);
        stop_current(true); /* counts the loss; sink is no longer streaming -> delete + PA terminate */
        return;
    }
    if (m.state == MON_ST_STOPPING) {
        esp_ble_audio_bap_broadcast_sink_delete(m.sink);
        m.sink = NULL;
        if (m.cfg.on_stream_stopped) {
            m.cfg.on_stream_stopped(m.cfg.ctx);
        }
        if (m.sync_handle != PA_HANDLE_NONE && mon_gap_pa_sync_terminate(m.sync_handle) == 0) {
            timer_arm(STOP_WAIT_MS); /* PA-lost event finishes the teardown */
        } else {
            back_to_scanning();
        }
    }
}

static esp_ble_audio_bap_broadcast_sink_cb_t s_sink_cb = {
    .base_recv = base_recv_cb,
    .syncable = syncable_cb,
    .stopped = sink_stopped_cb,
};

static void stream_started_cb(esp_ble_audio_bap_stream_t *stream)
{
    mon_stream_t *ms = (mon_stream_t *)stream; /* stream is the first member */
    if (++m.n_started < m.n_streams) {
        return;
    }
    m.state = MON_ST_STREAMING;
    window_begin();
    timer_arm(m.dwell_ms);
    ESP_LOGI(TAG, "monitoring \"%s\": %u BIS", m.cur >= 0 ? m.tab[m.cur].name : "?", m.n_streams);

    const esp_ble_audio_bap_stream_t *s0 = &m.streams[0].stream;
    if (m.cfg.on_stream_started && s0->codec_cfg != NULL) {
        esp_ble_audio_codec_cfg_freq_t f;
        esp_ble_audio_codec_cfg_frame_dur_t d;
        uint32_t hz = 0, us = 0;
        uint16_t oct = 0;
        if (esp_ble_audio_codec_cfg_get_freq(s0->codec_cfg, &f) == ESP_OK &&
            esp_ble_audio_codec_cfg_freq_to_freq_hz(f, &hz) == ESP_OK &&
            esp_ble_audio_codec_cfg_get_frame_dur(s0->codec_cfg, &d) == ESP_OK &&
            esp_ble_audio_codec_cfg_frame_dur_to_frame_dur_us(d, &us) == ESP_OK &&
            esp_ble_audio_codec_cfg_get_octets_per_frame(s0->codec_cfg, &oct) == ESP_OK) {
            m.cfg.on_stream_started(hz, us, oct, m.cfg.ctx);
        }
    }
    (void)ms;
}

static void stream_stopped_cb(esp_ble_audio_bap_stream_t *stream, uint8_t reason)
{
    if (m.n_started > 0) {
        m.n_started--;
    }
}

static void stream_recv_cb(esp_ble_audio_bap_stream_t *stream, const esp_ble_iso_recv_info_t *info,
                           const uint8_t *data, uint16_t len)
{
    mon_stream_t *ms = (mon_stream_t *)stream;
    bool valid = (info->flags & ESP_BLE_ISO_FLAGS_VALID) != 0;
    bool lost = (info->flags & ESP_BLE_ISO_FLAGS_LOST) != 0;
    bool error = (info->flags & ESP_BLE_ISO_FLAGS_ERROR) != 0;

    if (m.cur >= 0 && m.state == MON_ST_STREAMING) {
        mon_bcast_t *b = &m.tab[m.cur];
        mon_counts_t *w = &b->win, *wb = &b->win_bis[ms->slot], *tt = &b->total;
        taskENTER_CRITICAL(&m.lock);
        w->recv++, wb->recv++, tt->recv++;
        if (valid) {
            w->valid++, wb->valid++, tt->valid++;
            if (len == 0) {
                w->null_sdu++, wb->null_sdu++, tt->null_sdu++;
            }
        }
        if (lost) {
            w->lost++, wb->lost++, tt->lost++;
        }
        if (error) {
            w->err++, wb->err++, tt->err++;
        }
        taskEXIT_CRITICAL(&m.lock);
    }
    if (m.cfg.on_sdu) {
        m.cfg.on_sdu(ms->slot, data, len, valid && !lost && !error && len > 0, m.cfg.ctx);
    }
}

static esp_ble_audio_bap_stream_ops_t s_stream_ops = {
    .started = stream_started_cb,
    .stopped = stream_stopped_cb,
    .recv = stream_recv_cb,
};

/* The scan delegator (BASS) is mandatory for the broadcast sink; no Assistant ever connects to
 * the monitor (it does not advertise), so no callback is needed. */
static esp_ble_audio_bap_scan_delegator_cb_t s_scan_delegator_cb;

/* ------------------------------------------------------------------------- */
/* NimBLE host bring-up                                                       */
/* ------------------------------------------------------------------------- */

static void host_on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "no usable BT address (%d)", rc);
    }
    xSemaphoreGive(m.sync_sem);
}

static void host_on_reset(int reason)
{
    ESP_LOGW(TAG, "NimBLE host reset, reason %d", reason);
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */

esp_err_t mon_start(const mon_cfg_t *cfg)
{
    if (cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(&m, 0, sizeof m);
    portMUX_INITIALIZE(&m.lock);
    m.cfg = *cfg;
    strlcpy(m.prefix, cfg->name_prefix ? cfg->name_prefix : "", sizeof m.prefix);
    strlcpy(m.pin, cfg->pin_name ? cfg->pin_name : "", sizeof m.pin);
    m.dwell_ms = (cfg->dwell_s ? cfg->dwell_s : 30) * 1000u;
    m.cur = -1;
    m.last = MON_MAX_BROADCASTS - 1;
    m.sync_handle = PA_HANDLE_NONE;
    for (int i = 0; i < MON_MAX_BIS; i++) {
        m.streams[i].slot = (uint8_t)i;
        m.streams[i].stream.ops = &s_stream_ops;
        m.streams_p[i] = &m.streams[i].stream;
    }

    m.sync_sem = xSemaphoreCreateBinary();
    if (m.sync_sem == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = nimble_port_init();
    if (err) {
        ESP_LOGE(TAG, "nimble_port_init failed %d", err);
        return err;
    }
    ble_hs_cfg.sync_cb = host_on_sync;
    ble_hs_cfg.reset_cb = host_on_reset;
    nimble_port_freertos_init(host_task);
    if (xSemaphoreTake(m.sync_sem, pdMS_TO_TICKS(5000)) != pdTRUE) {
        ESP_LOGE(TAG, "NimBLE host did not sync");
        return ESP_ERR_TIMEOUT;
    }
    ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, m.addr_lsb, NULL);

    esp_ble_audio_init_info_t info = {.gap_cb = gap_app_cb};
    const esp_ble_audio_pacs_register_param_t pacs = {.snk_pac = true};
    err = esp_ble_audio_common_init(&info);
    if (err == ESP_OK) {
        err = esp_ble_audio_pacs_register(&pacs);
    }
    if (err == ESP_OK) {
        err = esp_ble_audio_pacs_cap_register(ESP_BLE_AUDIO_DIR_SINK, &s_pacs_cap);
    }
    if (err == ESP_OK) {
        err = esp_ble_audio_bap_scan_delegator_register(&s_scan_delegator_cb);
    }
    if (err == ESP_OK) {
        err = esp_ble_audio_bap_broadcast_sink_register_cb(&s_sink_cb);
    }
    if (err == ESP_OK) {
        err = esp_ble_audio_common_start(NULL);
    }
    if (err) {
        ESP_LOGE(TAG, "LE Audio init failed %d", err);
        return err;
    }
    k_work_init_delayable(&m.timer, timer_handler);

    m.state = MON_ST_SCANNING;
    if (mon_gap_scan_start() != 0) {
        return ESP_FAIL;
    }
    m.scanning = true;
    ESP_LOGI(TAG, "scanning (prefix \"%s\", pin \"%s\", dwell %" PRIu32 " s)", m.prefix, m.pin, m.dwell_ms / 1000);
    return ESP_OK;
}

size_t mon_snapshot(mon_bcast_t *out, size_t max, int *current, mon_state_t *state, uint32_t *dwell_elapsed_ms)
{
    size_t n = 0;
    int cur_copy = -1;
    uint32_t t = now_ms();
    taskENTER_CRITICAL(&m.lock);
    for (int i = 0; i < MON_MAX_BROADCASTS && n < max; i++) {
        if (!m.tab[i].used) {
            continue;
        }
        out[n] = m.tab[i];
        if (i == m.cur) {
            cur_copy = (int)n;
            if (m.state == MON_ST_STREAMING) {
                out[n].win_ms = t - m.win_start_ms; /* running window */
            }
        }
        n++;
    }
    mon_state_t st = m.state;
    uint32_t start = m.win_start_ms;
    taskEXIT_CRITICAL(&m.lock);
    if (current) {
        *current = cur_copy;
    }
    if (state) {
        *state = st;
    }
    if (dwell_elapsed_ms) {
        *dwell_elapsed_ms = st == MON_ST_STREAMING ? t - start : 0;
    }
    return n;
}

void mon_get_address(uint8_t addr_msb_first[6])
{
    for (int i = 0; i < 6; i++) {
        addr_msb_first[i] = m.addr_lsb[5 - i];
    }
}
