/*
 * SPDX-FileCopyrightText: 2021-2022 Nordic Semiconductor ASA
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Auracast broadcast source: ESP-BLE-AUDIO (BAP broadcast source + PBP announcement) on NimBLE.
 * Based on the structure of ESP-IDF examples/bluetooth/esp_ble_audio/bap/broadcast_source.
 * The pure part (slot-to-BIG plan, presets, advertising data, BASE budget) is bcast_layout.c.
 */
#include "bcast.h"

#include <errno.h>
#include <inttypes.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_hs_hci.h"
#include "host/util/util.h"

#include "esp_ble_audio_lc3_defs.h"
#include "esp_ble_audio_bap_api.h"
#include "esp_ble_audio_bap_lc3_preset_defs.h"
#include "esp_ble_audio_codec_api.h"
#include "esp_ble_audio_common_api.h"
#include "esp_ble_audio_pbp_api.h"
#include "esp_ble_iso_common_api.h"

#include "audio_ring.h"
#include "auracast_meta.h"
#include "bcast_layout.h"

static const char *TAG = "bcast";

#if CONFIG_AURACAST_TX_LAYOUT_SUBGROUPS
#define LAYOUT_IS_SUBGROUPS 1
#define LAYOUT_BIGS      1
/* tx_app's CONFIG_AURACAST_TX_SUBGROUP_SLOTS (1..4) sizes the one broadcast. */
#define MAX_SLOTS_LAYOUT CONFIG_AURACAST_TX_SUBGROUP_SLOTS
#define SLOTS_PER_BIG    MAX_SLOTS_LAYOUT /* every slot in the one broadcast */
#else
#define LAYOUT_IS_SUBGROUPS 0
#define LAYOUT_BIGS      CONFIG_AURACAST_TX_BIG_COUNT
#define SLOTS_PER_BIG    CONFIG_AURACAST_TX_SLOTS_PER_BIG
#define MAX_SLOTS_LAYOUT (LAYOUT_BIGS * SLOTS_PER_BIG)
#endif

#if CONFIG_AURACAST_TX_BENCH_LOG_BIG_INFO
#define LOG_BIG_INFO true
#else
#define LOG_BIG_INFO false
#endif

/* Bench (AURACAST_TX_BENCH_BOARD_B): the second board of a two-board test. */
#if CONFIG_AURACAST_TX_BENCH_BOARD_B
#define BOARD_B 1
#else
#define BOARD_B 0
#endif
#define BOARD_B_EXT_MS   5 /* extended advertising shift of board B (ms) */
#define BOARD_B_PA_UNITS 3 /* periodic advertising shift of board B (1.25 ms units) */

#if CONFIG_AURACAST_TX_BENCH_ADV_PER_SET
#define ADV_PER_SET 1
#else
#define ADV_PER_SET 0
#endif

#if CONFIG_AURACAST_TX_BENCH_PBA_NO_PI
#define PBA_NO_PI 1
#else
#define PBA_NO_PI 0
#endif

#if CONFIG_AURACAST_TX_ADV_RANDOM_ADDR
#define USE_RANDOM_ADDR 1
#else
#define USE_RANDOM_ADDR 0
#endif

#if CONFIG_AURACAST_TX_STEREO_PAIR
#define BIS_PER_SLOT 2 /* Front Left + Front Right, the same frame */
#else
#define BIS_PER_SLOT 1
#endif
/* Bench (AURACAST_TX_BENCH_MIRROR_BIS): extra subgroups whose BIS repeat a slot. Mirror m goes to BIG
 * m mod BIGs and repeats a slot of that BIG (subgroups layout: slot m mod slots). */
#if defined(CONFIG_AURACAST_TX_BENCH_MIRROR_BIS)
#define MIRROR_BIS CONFIG_AURACAST_TX_BENCH_MIRROR_BIS
#else
#define MIRROR_BIS 0
#endif
#define MIRROR_MAX 2

/* AURACAST_TX_BASE_SINGLE_PDU (default on since 2026-10-24): Program_Info budget that keeps the BASE in
 * one AUX_SYNC_IND next to the BIGInfo (214 octets, 190 for an encrypted BIG). */
#if CONFIG_AURACAST_TX_BASE_SINGLE_PDU
#define BASE_SINGLE_PDU true
#else
#define BASE_SINGLE_PDU false
#endif

/* AURACAST_TX_PI_ASCII: Program_Info sent ASCII-safe in the PBA only, or in the BASE too. */
#if CONFIG_AURACAST_TX_PI_ASCII_PBA || CONFIG_AURACAST_TX_PI_ASCII_ALL
#define PI_ASCII_PBA 1
#else
#define PI_ASCII_PBA 0
#endif
#if CONFIG_AURACAST_TX_PI_ASCII_ALL
#define PI_ASCII_BASE 1
#else
#define PI_ASCII_BASE 0
#endif

/* Research M8: one fixed, known presentation delay that every receiver supports; the laptop player
 * compensates the end-to-end latency (ADR-0015). The Immediate Rendering flag is never sent. */
#define PRESENTATION_DELAY_US 40000u

#if CONFIG_BT_LE_ADV_SCHED_PRIO_HIGH_LEVEL && CONFIG_BT_LE_PERIODIC_ADV_SCHED_PRIO_HIGH_LEVEL
#define ADV_PRIO_HIGH 1
#else
#define ADV_PRIO_HIGH 0
#endif

/* Bench (AURACAST_TX_BENCH_SUBGROUP_ROTATE): subgroup i carries slot (i + n) mod slots, so a slot's
 * audio and texts move to another BIS index together. */
#if defined(CONFIG_AURACAST_TX_BENCH_SUBGROUP_ROTATE)
#define SUBGROUP_ROTATE CONFIG_AURACAST_TX_BENCH_SUBGROUP_ROTATE
#else
#define SUBGROUP_ROTATE 0
#endif
#define LAYOUT_BIS  (MAX_SLOTS_LAYOUT * BIS_PER_SLOT + MIRROR_BIS)
#define BIS_PER_BIG (SLOTS_PER_BIG * BIS_PER_SLOT + MIRROR_BIS)

/* The layout against bcast.h, the controller limits and this build's stack sizes: a mismatch
 * fails the build instead of the boot. */
_Static_assert(BCAST_CTRL_MAX_BIGS == BCAST_LAY_MAX_BIGS && BCAST_CTRL_MAX_BIS == BCAST_LAY_MAX_BIS,
               "bcast.h and bcast_layout.h disagree on the controller limits");
_Static_assert(LAYOUT_BIGS >= 1 && LAYOUT_BIGS <= BCAST_CTRL_MAX_BIGS, "the S31 controller has 2 BIGs");
_Static_assert(MAX_SLOTS_LAYOUT <= BCAST_MAX_SLOTS && LAYOUT_BIS <= BCAST_CTRL_MAX_BIS,
               "more slots than bcast.h or the controller carries");
_Static_assert(CONFIG_BT_BAP_BROADCAST_SRC_COUNT >= LAYOUT_BIGS, "raise CONFIG_BT_BAP_BROADCAST_SRC_COUNT");
_Static_assert(CONFIG_BT_ISO_MAX_BIG >= LAYOUT_BIGS, "raise CONFIG_BT_ISO_MAX_BIG");
_Static_assert(CONFIG_BT_NIMBLE_ISO_BIG >= LAYOUT_BIGS, "raise CONFIG_BT_NIMBLE_ISO_BIG");
_Static_assert(CONFIG_BT_LE_ISO_BIG >= LAYOUT_BIGS, "raise CONFIG_BT_LE_ISO_BIG");
_Static_assert(CONFIG_BT_NIMBLE_MAX_EXT_ADV_INSTANCES >= LAYOUT_BIGS,
               "one advertising set per BIG: raise CONFIG_BT_NIMBLE_MAX_EXT_ADV_INSTANCES");
_Static_assert(CONFIG_BT_ISO_MAX_CHAN >= LAYOUT_BIS, "raise CONFIG_BT_ISO_MAX_CHAN");
_Static_assert(CONFIG_BT_NIMBLE_ISO_BIS >= LAYOUT_BIS && CONFIG_BT_LE_ISO_BIS >= LAYOUT_BIS,
               "raise CONFIG_BT_NIMBLE_ISO_BIS / CONFIG_BT_LE_ISO_BIS");
_Static_assert(MIRROR_BIS <= MIRROR_MAX, "at most 2 mirror BIS");
_Static_assert(CONFIG_BT_BAP_BROADCAST_SRC_SUBGROUP_COUNT >= SLOTS_PER_BIG + MIRROR_BIS &&
                   CONFIG_BT_BAP_BROADCAST_SRC_STREAM_COUNT >= BIS_PER_BIG,
               "raise CONFIG_BT_BAP_BROADCAST_SRC_SUBGROUP_COUNT / _STREAM_COUNT");
_Static_assert(CONFIG_BT_NIMBLE_ISO_BIS_PER_BIG >= BIS_PER_BIG && CONFIG_BT_LE_ISO_BIS_PER_BIG >= BIS_PER_BIG,
               "raise CONFIG_BT_NIMBLE_ISO_BIS_PER_BIG / CONFIG_BT_LE_ISO_BIS_PER_BIG");
_Static_assert(CONFIG_BT_AUDIO_CODEC_CFG_MAX_DATA_SIZE >= BCAST_LAY_LC3_CC_LEN, "LC3 configuration does not fit");
_Static_assert(CONFIG_BT_AUDIO_CODEC_CFG_MAX_METADATA_SIZE >=
                   BCAST_LAY_META_FIXED_LEN + BCAST_LAY_PI_HDR_LEN + BCAST_PROGRAM_INFO_MAX,
               "context + language + Program_Info do not fit CONFIG_BT_AUDIO_CODEC_CFG_MAX_METADATA_SIZE");

#if CONFIG_AURACAST_TX_MONO_AS_FLFR || CONFIG_AURACAST_TX_STEREO_PAIR
#define STREAM_LOCATION (ESP_BLE_AUDIO_LOCATION_FRONT_LEFT | ESP_BLE_AUDIO_LOCATION_FRONT_RIGHT)
#elif CONFIG_AURACAST_TX_MONO_AS_FL
#define STREAM_LOCATION ESP_BLE_AUDIO_LOCATION_FRONT_LEFT
#elif CONFIG_AURACAST_TX_MONO_AS_FR
#define STREAM_LOCATION ESP_BLE_AUDIO_LOCATION_FRONT_RIGHT
#elif CONFIG_AURACAST_TX_MONO_AS_FC
#define STREAM_LOCATION ESP_BLE_AUDIO_LOCATION_FRONT_CENTER
#else
#define STREAM_LOCATION ESP_BLE_AUDIO_LOCATION_MONO_AUDIO
#endif

/* The build's allocation (BCAST_ALLOC_BUILD) as the logs name it. */
#if CONFIG_AURACAST_TX_STEREO_PAIR
#define BUILD_ALLOC_NAME "FL/FR pair"
#elif CONFIG_AURACAST_TX_MONO_AS_OMITTED
#define BUILD_ALLOC_NAME "none (LTV left out)"
#elif CONFIG_AURACAST_TX_MONO_AS_FLFR
#define BUILD_ALLOC_NAME "FL+FR"
#elif CONFIG_AURACAST_TX_MONO_AS_FL
#define BUILD_ALLOC_NAME "FL"
#elif CONFIG_AURACAST_TX_MONO_AS_FR
#define BUILD_ALLOC_NAME "FR"
#elif CONFIG_AURACAST_TX_MONO_AS_FC
#define BUILD_ALLOC_NAME "FC"
#else
#define BUILD_ALLOC_NAME "mono (0)"
#endif

#define AD_TYPE_SERVICE_DATA16  0x16
#define STOP_TIMEOUT_MS         2000
#define QUEUE_BYTES             512   /* >= 3 frames of the largest SDU */

/* LC3 presets (study: 24_2_1 is what every Auracast receiver must decode; 24_2_2 = RTN 4), plus every
 * 48 kHz set of BAP Table 6.4 for the bench (AURACAST_TX_PRESET). bcast_lay_preset() picks the name. */
#define PRESET(n) \
    ESP_BLE_AUDIO_BAP_LC3_BROADCAST_PRESET_##n##_DEFINE(preset_##n, STREAM_LOCATION, ESP_BLE_AUDIO_CONTEXT_TYPE_MEDIA)
PRESET(24_2_1);
PRESET(24_2_2);
PRESET(48_1_1);
PRESET(48_1_2);
PRESET(48_2_1);
PRESET(48_2_2);
PRESET(48_3_1);
PRESET(48_3_2);
PRESET(48_4_1);
PRESET(48_4_2);
PRESET(48_5_1);
PRESET(48_5_2);
PRESET(48_6_1);
PRESET(48_6_2);
#undef PRESET

#define PRESET_ENTRY(n) {#n, &preset_##n}
static const struct {
    const char *name;
    esp_ble_audio_bap_lc3_preset_t *preset;
} k_presets[] = {
    PRESET_ENTRY(24_2_1), PRESET_ENTRY(24_2_2), PRESET_ENTRY(48_1_1), PRESET_ENTRY(48_1_2), PRESET_ENTRY(48_2_1),
    PRESET_ENTRY(48_2_2), PRESET_ENTRY(48_3_1), PRESET_ENTRY(48_3_2), PRESET_ENTRY(48_4_1), PRESET_ENTRY(48_4_2),
    PRESET_ENTRY(48_5_1), PRESET_ENTRY(48_5_2), PRESET_ENTRY(48_6_1), PRESET_ENTRY(48_6_2),
};
#undef PRESET_ENTRY

typedef struct {
    esp_ble_audio_bap_stream_t stream;
    esp_ble_audio_bap_stream_t stream_r; /* AURACAST_TX_STEREO_PAIR: the Front Right BIS */
    volatile bool started_r;
    uint16_t seq_r;
    bcast_slot_cfg_t cfg;
    bool configured;
    volatile bool started;
    volatile bool info_pending; /* AURACAST_TX_BENCH_LOG_BIG_INFO: log what the controller scheduled */
    uint16_t seq_num;
    uint32_t drift_pending;
    audio_ring_t queue;
    uint8_t queue_mem[QUEUE_BYTES];
    bcast_stats_t st;
    /* Per-slot codec configuration: ESP-BLE-AUDIO keeps data/meta as pointers. */
    esp_ble_audio_codec_cfg_t codec;
    uint8_t codec_data[CONFIG_BT_AUDIO_CODEC_CFG_MAX_DATA_SIZE];
    uint8_t codec_meta[CONFIG_BT_AUDIO_CODEC_CFG_MAX_METADATA_SIZE];
} slot_t;

/* A mirror BIS: its own subgroup, repeating slot `src`'s frames, with its own texts. */
typedef struct {
    esp_ble_audio_bap_stream_t stream;
    volatile bool started;
    uint16_t seq;
    int src;
    char lang[4];
    char pi[BCAST_PROGRAM_INFO_MAX + 1];
    esp_ble_audio_codec_cfg_t codec;
    uint8_t codec_data[CONFIG_BT_AUDIO_CODEC_CFG_MAX_DATA_SIZE];
    uint8_t codec_meta[CONFIG_BT_AUDIO_CODEC_CFG_MAX_METADATA_SIZE];
} mirror_t;

static struct {
    bcast_init_cfg_t cfg;
    esp_ble_audio_bap_lc3_preset_t *preset;
    const am_preset_t *am; /* the same preset in auracast_meta's table (name, rate, PBP quality) */
    slot_t slots[BCAST_MAX_SLOTS];
    mirror_t mirrors[MIRROR_MAX];
    bcast_lay_big_t plan[BCAST_LAY_MAX_BIGS];
    uint8_t n_bigs;
    esp_ble_audio_bap_broadcast_source_t *sources[BCAST_LAY_MAX_BIGS];
    bool src_started[BCAST_LAY_MAX_BIGS];
    bool adv_active[BCAST_LAY_MAX_BIGS]; /* advertising set configured */
    bool adv_added[BCAST_LAY_MAX_BIGS];  /* announced to the stack (broadcast_adv_add) */
    char group_name[BCAST_NAME_MAX + 1];
    bcast_alloc_t alloc[BCAST_LAY_MAX_BIGS]; /* bcast_set_allocation() */
    /* The metadata handed to esp_ble_audio_bap_broadcast_source_update_metadata(): kept, in case the
     * stack keeps the pointer. */
    uint8_t live_meta[BCAST_LAY_MAX_BIGS][CONFIG_BT_AUDIO_CODEC_CFG_MAX_METADATA_SIZE];
    uint8_t chmap[BCAST_CHAN_MAP_LEN];      /* the map the next start uses (all 37 by default) */
    uint8_t chmap_sent[BCAST_CHAN_MAP_LEN]; /* what the controller has (all 37 after its reset) */
    TickType_t chmap_tick;                  /* when the last classification was sent */
    bool chmap_sent_once;
    uint8_t silence[BCAST_MAX_SDU];
    struct k_work_delayable tick;
    bool tick_running;
    volatile bool on_air;
    SemaphoreHandle_t sync_sem;
    SemaphoreHandle_t stopped_sem;
    uint8_t addr_lsb[6];
} s;

/* ------------------------------------------------------------------------- */
/* Stream callbacks (ISO task context: no blocking)                           */
/* ------------------------------------------------------------------------- */

/* BIS-level Audio_Channel_Allocation of a stereo pair (BAP level 3): Front Left, Front Right. */
static uint8_t k_bis_fl[] = {0x05, 0x03, 0x01, 0x00, 0x00, 0x00};
static uint8_t k_bis_fr[] = {0x05, 0x03, 0x02, 0x00, 0x00, 0x00};

/* *right: the stream is the slot's Front Right BIS (stereo pair). */
static slot_t *slot_from_stream(const esp_ble_audio_bap_stream_t *stream, bool *right)
{
    for (int i = 0; i < BCAST_MAX_SLOTS; i++) {
        if (&s.slots[i].stream == stream || &s.slots[i].stream_r == stream) {
            *right = &s.slots[i].stream_r == stream;
            return &s.slots[i];
        }
    }
    return NULL;
}

static mirror_t *mirror_from_stream(const esp_ble_audio_bap_stream_t *stream)
{
    for (int m = 0; m < MIRROR_MAX; m++) {
        if (&s.mirrors[m].stream == stream) {
            return &s.mirrors[m];
        }
    }
    return NULL;
}

static void send_one(slot_t *sl)
{
    uint8_t sdu[BCAST_MAX_SDU];
    uint16_t len = s.preset->qos.sdu;

    if (!audio_ring_read_all(&sl->queue, sdu, len)) {
        memcpy(sdu, s.silence, len);
        sl->st.sdu_underrun++;
    }
    esp_err_t err = esp_ble_audio_bap_stream_send(&sl->stream, sdu, len, sl->seq_num);
    if (BIS_PER_SLOT == 2 && sl->started_r) {
        /* The same frame on the Front Right BIS; its counters are the slot's. */
        if (esp_ble_audio_bap_stream_send(&sl->stream_r, sdu, len, sl->seq_r) == ESP_OK) {
            sl->seq_r++;
        } else {
            sl->st.send_err++;
        }
    }
    for (int m = 0; m < MIRROR_BIS; m++) {
        mirror_t *mi = &s.mirrors[m];
        if (mi->started && mi->src == (int)(sl - s.slots)) {
            if (esp_ble_audio_bap_stream_send(&mi->stream, sdu, len, mi->seq) == ESP_OK) {
                mi->seq++;
            } else {
                sl->st.send_err++;
            }
        }
    }
    if (err) {
        sl->st.send_err++;
        return;
    }
    sl->seq_num++;
    sl->st.sdu_sent++;
}

static void tick_handler(struct k_work *work)
{
    for (int i = 0; i < s.cfg.slot_count; i++) {
        slot_t *sl = &s.slots[i];
        if (!sl->started) {
            continue;
        }
        uint32_t n = 1 + sl->drift_pending;
        sl->drift_pending = 0;
        for (uint32_t k = 0; k < n; k++) {
            send_one(sl);
        }
    }
    if (s.cfg.tick_cb) {
        s.cfg.tick_cb(s.cfg.tick_arg);
    }
}

static void stream_started_cb(esp_ble_audio_bap_stream_t *stream)
{
    bool right = false;
    mirror_t *mi = mirror_from_stream(stream);
    if (mi != NULL) {
        mi->seq = 0;
        mi->started = true;
        ESP_LOGI(TAG, "mirror BIS %d on air (repeats slot %d, labelled %s)", (int)(mi - s.mirrors), mi->src,
                 mi->lang);
        return;
    }
    slot_t *sl = slot_from_stream(stream, &right);
    if (sl == NULL) {
        return;
    }
    if (right) {
        sl->seq_r = 0;
        sl->started_r = true;
        ESP_LOGI(TAG, "slot %d right BIS on air", (int)(sl - s.slots));
        return;
    }
    sl->seq_num = 0;
    sl->drift_pending = 0;
    sl->started = true;
    sl->info_pending = LOG_BIG_INFO;
    sl->st.state = BCAST_STATE_ON_AIR;
    ESP_LOGI(TAG, "slot %d on air (\"%s\", %s)", (int)(sl - s.slots), sl->cfg.name, sl->cfg.lang);

    if (!s.tick_running) {
        /* The work item runs in the ISO task, like the ESP-IDF example scheduler. */
        if (k_work_schedule_periodic_us(&s.tick, s.preset->qos.interval) == 0) {
            s.tick_running = true;
        } else {
            ESP_LOGE(TAG, "tick scheduler start failed");
        }
    }
    send_one(sl);
}

static void stream_stopped_cb(esp_ble_audio_bap_stream_t *stream, uint8_t reason)
{
    bool right = false;
    mirror_t *mi = mirror_from_stream(stream);
    if (mi != NULL) {
        mi->started = false;
        return;
    }
    slot_t *sl = slot_from_stream(stream, &right);
    if (sl == NULL) {
        return;
    }
    if (right) {
        sl->started_r = false;
        return;
    }
    sl->started = false;
    sl->st.state = BCAST_STATE_IDLE;
    ESP_LOGI(TAG, "slot %d stopped, reason 0x%02x", (int)(sl - s.slots), reason);

    bool any = false;
    for (int i = 0; i < s.cfg.slot_count; i++) {
        any |= s.slots[i].started;
    }
    if (!any && s.tick_running) {
        k_work_cancel_delayable(&s.tick);
        s.tick_running = false;
    }
}

static void stream_sent_cb(esp_ble_audio_bap_stream_t *stream, void *user_data)
{
    bool right = false;
    slot_t *sl = slot_from_stream(stream, &right);
    const esp_ble_iso_tx_cb_info_t *info = user_data;
    if (sl == NULL || info == NULL) {
        return;
    }
#ifdef BT_ISO_TX_CB_INFO_VERSION
    /* ESP-IDF master from 2026-10 (0d5905e2): one entry per SDU, no drift flag. An entry with
     * more set comes again in a final report and is skipped. Unframed: pdu_cnt - txd_cnt Data PDUs
     * were never sent. late (handled at or after the anchor) is counted in drift_events for the
     * logs only: it does not add an SDU to the next tick as the pin's drift flag does. */
    bool unframed = info->framing == ESP_BLE_ISO_FRAMING_UNFRAMED;
    sl->st.tx_completed += info->sdu_dropped;
    for (size_t i = 0; i < info->sdu_cnt && i < BT_ISO_TX_CB_SDU_MAX; i++) {
        if (unframed && info->sdu[i].unf.more) {
            continue;
        }
        sl->st.tx_completed++;
        if (!unframed) {
            continue;
        }
        if (info->sdu[i].unf.pdu_cnt > info->sdu[i].unf.txd_cnt) {
            sl->st.tx_not_sent += info->sdu[i].unf.pdu_cnt - info->sdu[i].unf.txd_cnt;
        }
        if (!right && info->sdu[i].unf.late) {
            sl->st.drift_events++;
        }
    }
#else
    sl->st.tx_completed += info->completed_pkts;
    sl->st.tx_not_sent += info->not_txd_pkts;
    if (right) {
        return; /* the left BIS paces the slot (drift) */
    }
    for (size_t i = 0; i < info->pkt_cnt; i++) {
        if (info->pkt[i].drift) {
            sl->drift_pending++;
            sl->st.drift_events++;
        }
    }
#endif
}

static esp_ble_audio_bap_stream_ops_t stream_ops = {
    .started = stream_started_cb,
    .stopped = stream_stopped_cb,
    .sent = stream_sent_cb,
};

static void source_started_cb(esp_ble_audio_bap_broadcast_source_t *source)
{
    ESP_LOGI(TAG, "broadcast source started");
}

static void source_stopped_cb(esp_ble_audio_bap_broadcast_source_t *source, uint8_t reason)
{
    ESP_LOGI(TAG, "broadcast source stopped, reason 0x%02x", reason);
    xSemaphoreGive(s.stopped_sem);
}

static esp_ble_audio_bap_broadcast_source_cb_t source_cb = {
    .started = source_started_cb,
    .stopped = source_stopped_cb,
};

/* ------------------------------------------------------------------------- */
/* NimBLE host bring-up                                                       */
/* ------------------------------------------------------------------------- */

static void host_on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "no usable BT address (%d)", rc);
    }
    xSemaphoreGive(s.sync_sem);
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

static int gap_event_cb(struct ble_gap_event *event, void *arg)
{
    return 0; /* non-connectable broadcaster */
}

/* ------------------------------------------------------------------------- */
/* Advertising                                                                */
/* ------------------------------------------------------------------------- */

static size_t put_ad(uint8_t *buf, size_t pos, size_t cap, uint8_t type, const uint8_t *data, size_t len)
{
    if (pos + 2 + len > cap || len > 254) {
        return 0;
    }
    buf[pos] = (uint8_t)(len + 1);
    buf[pos + 1] = type;
    memcpy(buf + pos + 2, data, len);
    return pos + 2 + len;
}

static int adv_set_mbuf(uint8_t instance, const uint8_t *data, size_t len, bool periodic)
{
    struct os_mbuf *m = os_msys_get_pkthdr(len, 0);
    if (m == NULL) {
        return BLE_HS_ENOMEM;
    }
    int rc = os_mbuf_append(m, data, len);
    if (rc) {
        os_mbuf_free_chain(m);
        return rc;
    }
    return periodic ? ble_gap_periodic_adv_set_data(instance, m) : ble_gap_ext_adv_set_data(instance, m);
}

/* Name of broadcast b: the subgroups layout uses the group name; otherwise the BIG is named after its
 * first slot. */
static const char *big_name(uint8_t b)
{
    return LAYOUT_IS_SUBGROUPS ? s.group_name : s.slots[s.plan[b].first_slot].cfg.name;
}

static bool big_encrypted(uint8_t b)
{
    return s.slots[s.plan[b].first_slot].cfg.encrypted;
}

/* Program_Info of broadcast b's PBA: only for a one-slot BIG (NULL otherwise), ASCII-safe on request. */
static const char *big_pba_pi(uint8_t b, char buf[BCAST_PROGRAM_INFO_MAX + 1])
{
    const slot_t *first = &s.slots[s.plan[b].first_slot];
    if (LAYOUT_IS_SUBGROUPS || s.plan[b].n_slots != 1 || PBA_NO_PI) {
        return NULL;
    }
    if (PI_ASCII_PBA) {
        bcast_lay_pi_ascii_safe(first->cfg.lang, first->cfg.program_info, buf, BCAST_PROGRAM_INFO_MAX + 1);
        return buf;
    }
    return first->cfg.program_info;
}

/* Extended advertising data of broadcast b (BAA, PBA, Broadcast_Name); live = the set is advertising
 * (NimBLE then takes up to 251 octets in one HCI op). Returns the length, or -1. */
static int ext_data_set(uint8_t b, bool live)
{
    /* One task at a time (bcast_start / bcast_update_slot_labels): static buffers keep the stack small. */
    static uint8_t ext[BCAST_LAY_EXT_ADV_LIVE_MAX];
    char pi_buf[BCAST_PROGRAM_INFO_MAX + 1];
    const slot_t *first = &s.slots[s.plan[b].first_slot];
    const char *name = big_name(b);

    /* Built here, not with esp_ble_audio_pbp_get_announcement(): that call refuses a metadata
     * pointer with length 0 (no Program_Info), which kept the subgroups layout off the air. */
    int len = bcast_lay_ext_adv(ext, sizeof ext, first->cfg.broadcast_id, name, first->cfg.encrypted,
                                big_pba_pi(b, pi_buf), s.am);
#if CONFIG_AURACAST_TX_BENCH_APPEARANCE
    if (len > 0) {
        /* Bench: GAP Appearance 'Broadcast Audio Source' (some assistants may filter on it). */
        len = bcast_lay_ext_adv_add_appearance(ext, (size_t)len, sizeof ext, BCAST_LAY_APPEARANCE_BROADCAST_SRC);
    }
#endif
    if (len <= 0) {
        ESP_LOGE(TAG, "ext adv data(%u): build failed %d (name \"%s\")", b, len, name);
        return -1;
    }
    int rc = adv_set_mbuf(b, ext, (size_t)len, false);
    if (rc) {
        ESP_LOGE(TAG, "ext adv data(%u): %d octets refused%s, rc %d", b, len, live ? " on air" : "", rc);
        return -1;
    }
    return len;
}

/* The BASE the stack builds for broadcast b, UUID 0x1851 first (static storage). */
static esp_err_t base_get(uint8_t b, const uint8_t **data, uint16_t *len)
{
    /* Room for more than one AD structure holds: an oversized BASE is reported, not cut off. */
    NET_BUF_SIMPLE_DEFINE_STATIC(base_buf, 2 * BCAST_LAY_BASE_MAX);
    net_buf_simple_reset(&base_buf);
    if (esp_ble_audio_bap_broadcast_source_get_base(s.sources[b], &base_buf) != ESP_OK) {
        ESP_LOGE(TAG, "get BASE(%u) failed", b);
        return ESP_FAIL;
    }
    *data = base_buf.data;
    *len = base_buf.len;
    return ESP_OK;
}

/* Periodic advertising data of broadcast b: the BASE in one AD structure (so at most
 * BCAST_LAY_BASE_MAX octets; NimBLE splits it into HCI fragments while the train is off). live = the
 * train runs: one HCI op, at most BCAST_LAY_PER_ADV_LIVE_MAX octets. */
static esp_err_t base_data_set(uint8_t b, bool live, uint16_t *base_len)
{
    static uint8_t per[2 + BCAST_LAY_BASE_MAX];
    const uint8_t *base;
    uint16_t len;
    esp_err_t err = base_get(b, &base, &len);
    if (err) {
        return err;
    }
    *base_len = len;
    if (len > BCAST_LAY_BASE_MAX) {
        ESP_LOGE(TAG, "BASE(%u) is %u octets, one AD structure holds %d", b, len, BCAST_LAY_BASE_MAX);
        return ESP_ERR_INVALID_SIZE;
    }
    size_t one_pdu = bcast_lay_base_budget(true, big_encrypted(b));
    if (len > one_pdu) {
        /* Bench 2026-10-22: one receiver maker's app did not find a BASE that needs an AUX_CHAIN_IND. */
        ESP_LOGW(TAG, "BASE(%u) is %u octets: more than one AUX_SYNC_IND holds (%u), some receivers will not "
                      "find it (AURACAST_TX_BASE_SINGLE_PDU)", b, len, (unsigned)one_pdu);
    }
    size_t per_len = put_ad(per, 0, sizeof per, AD_TYPE_SERVICE_DATA16, base, len);
    int rc = per_len ? adv_set_mbuf(b, per, per_len, true) : BLE_HS_EINVAL;
    if (rc) {
        ESP_LOGE(TAG, "periodic adv data(%u): %u octets refused%s, rc %d", b, (unsigned)per_len, live ? " on air" : "",
                 rc);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* The advertising intervals against the SIG / Zephyr advice (research M10), for the bench log. */
static void log_adv_intervals(uint8_t b, uint32_t ext_min_us, uint32_t ext_max_us, uint32_t pa_min_us, uint32_t pa_max_us)
{
    unsigned f = bcast_lay_adv_advice(ext_min_us, ext_max_us, pa_min_us, pa_max_us);
    ESP_LOG_LEVEL(f ? ESP_LOG_WARN : ESP_LOG_INFO, TAG,
                  "adv intervals(%u): ext %" PRIu32 ".%02" PRIu32 "..%" PRIu32 ".%02" PRIu32 " ms, periodic %" PRIu32
                  ".%02" PRIu32 "..%" PRIu32 ".%02" PRIu32 " ms (advice: ext 30-60, periodic 60-100%s%s%s%s)",
                  b, ext_min_us / 1000, ext_min_us % 1000 / 10, ext_max_us / 1000, ext_max_us % 1000 / 10,
                  pa_min_us / 1000, pa_min_us % 1000 / 10, pa_max_us / 1000, pa_max_us % 1000 / 10,
                  f ? ";" : ": ok", (f & BCAST_LAY_ADV_EXT_SLOW) ? " ext slower" : "",
                  (f & BCAST_LAY_ADV_EXT_FAST) ? " ext faster" : "",
                  (f & (BCAST_LAY_ADV_PA_SLOW | BCAST_LAY_ADV_PA_FAST)) ? " periodic outside" : "");
}

static const char *alloc_name(uint8_t b)
{
    static const char *const k_names[] = {BUILD_ALLOC_NAME, "none (LTV left out)", "mono (0)", "FL", "FR", "FC", "FL+FR"};
    bcast_alloc_t a = BIS_PER_SLOT == 2 ? BCAST_ALLOC_BUILD : s.alloc[b];
    return (unsigned)a < sizeof k_names / sizeof k_names[0] ? k_names[a] : "?";
}

static esp_err_t adv_start(uint8_t instance)
{
    struct ble_gap_ext_adv_params ep = {0};
    struct ble_gap_periodic_adv_params pp = {0};
    int rc;

    ep.connectable = 0;
    ep.scannable = 0;
    ep.legacy_pdu = 0;
    ep.own_addr_type = USE_RANDOM_ADDR ? BLE_OWN_ADDR_RANDOM : BLE_OWN_ADDR_PUBLIC;
    ep.primary_phy = BLE_HCI_LE_PHY_1M;
    ep.secondary_phy = BLE_HCI_LE_PHY_2M;
    ep.tx_power = s.cfg.adv_tx_power_dbm;
    ep.sid = instance;
    /* Bench (AURACAST_TX_BENCH_ADV_OFFSET_MS / _RANGE_MS): each set on its own interval, and a range the
     * controller may pick from, so advertising does not lock into the BIG's 10 ms grid. */
    unsigned adv_off = instance * CONFIG_AURACAST_TX_BENCH_ADV_OFFSET_MS;
    ep.itvl_min = BLE_GAP_ADV_ITVL_MS(CONFIG_AURACAST_EXT_ADV_INTERVAL_MS + adv_off);
    ep.itvl_max = BLE_GAP_ADV_ITVL_MS(CONFIG_AURACAST_EXT_ADV_INTERVAL_MS + adv_off + CONFIG_AURACAST_TX_BENCH_ADV_RANGE_MS);

#if CONFIG_AURACAST_TX_BENCH_ADV_PER_SET
    if (instance < BCAST_LAY_MAX_BIGS) {
        static const uint16_t k_ext[BCAST_LAY_MAX_BIGS][2] = {
            {CONFIG_AURACAST_TX_BENCH_EXT0_MIN_MS, CONFIG_AURACAST_TX_BENCH_EXT0_MAX_MS},
            {CONFIG_AURACAST_TX_BENCH_EXT1_MIN_MS, CONFIG_AURACAST_TX_BENCH_EXT1_MAX_MS},
        };
        uint16_t emin = k_ext[instance][0] + (BOARD_B ? BOARD_B_EXT_MS : 0);
        uint16_t emax = k_ext[instance][1] + (BOARD_B ? BOARD_B_EXT_MS : 0);
        emax = emax < emin ? emin : emax;
        ep.itvl_min = BLE_GAP_ADV_ITVL_MS(emin);
        ep.itvl_max = BLE_GAP_ADV_ITVL_MS(emax);
    }
#endif
    rc = ble_gap_ext_adv_configure(instance, &ep, NULL, gap_event_cb, NULL);
    if (rc) {
        ESP_LOGE(TAG, "ext adv configure(%u) failed %d", instance, rc);
        return ESP_FAIL;
    }
    /* Marked at once, so a failure below still removes the configured set. */
    s.adv_active[instance] = true;

    ble_addr_t own = {.type = BLE_ADDR_PUBLIC};
    memcpy(own.val, s.addr_lsb, sizeof own.val);
    if (USE_RANDOM_ADDR) {
        own.type = BLE_ADDR_RANDOM;
        bcast_lay_static_addr(s.addr_lsb, instance, own.val);
        rc = ble_gap_ext_adv_set_addr(instance, &own);
        if (rc) {
            ESP_LOGE(TAG, "adv set address(%u) failed %d", instance, rc);
            return ESP_FAIL;
        }
    }

    int ext_len = ext_data_set(instance, false);
    if (ext_len < 0) {
        return ESP_FAIL;
    }

    pp.include_tx_power = 0;
    pp.itvl_min = BLE_GAP_PERIODIC_ITVL_MS(CONFIG_AURACAST_PA_INTERVAL_MS + adv_off);
    pp.itvl_max = BLE_GAP_PERIODIC_ITVL_MS(CONFIG_AURACAST_PA_INTERVAL_MS + adv_off + CONFIG_AURACAST_TX_BENCH_ADV_RANGE_MS);
#if CONFIG_AURACAST_TX_BENCH_ADV_PER_SET
    /* Bench: exact per-set intervals; periodic in its own 1.25 ms units, so it can sit off the 10 ms grid. */
    static const uint16_t k_ext_ms[BCAST_LAY_MAX_BIGS][2] = {
        {CONFIG_AURACAST_TX_BENCH_EXT0_MIN_MS, CONFIG_AURACAST_TX_BENCH_EXT0_MAX_MS},
        {CONFIG_AURACAST_TX_BENCH_EXT1_MIN_MS, CONFIG_AURACAST_TX_BENCH_EXT1_MAX_MS},
    };
    static const uint16_t k_pa_u[BCAST_LAY_MAX_BIGS][2] = {
        {CONFIG_AURACAST_TX_BENCH_PA0_MIN_UNITS, CONFIG_AURACAST_TX_BENCH_PA0_MAX_UNITS},
        {CONFIG_AURACAST_TX_BENCH_PA1_MIN_UNITS, CONFIG_AURACAST_TX_BENCH_PA1_MAX_UNITS},
    };
    if (instance < BCAST_LAY_MAX_BIGS) {
        uint16_t emin = k_ext_ms[instance][0] + (BOARD_B ? BOARD_B_EXT_MS : 0);
        uint16_t emax = k_ext_ms[instance][1] + (BOARD_B ? BOARD_B_EXT_MS : 0);
        uint16_t pmin = k_pa_u[instance][0] + (BOARD_B ? BOARD_B_PA_UNITS : 0);
        uint16_t pmax = k_pa_u[instance][1] + (BOARD_B ? BOARD_B_PA_UNITS : 0);
        emax = emax < emin ? emin : emax;
        pmax = pmax < pmin ? pmin : pmax;
        pp.itvl_min = pmin; /* the extended interval was set before ble_gap_ext_adv_configure() */
        pp.itvl_max = pmax;
        ESP_LOGW(TAG, "BENCH: set %u ext adv %u..%u ms, periodic %u..%u x 1.25 ms (%u.%02u..%u.%02u ms)", instance,
                 emin, emax, pmin, pmax, pmin * 125u / 100u, pmin * 125u % 100u, pmax * 125u / 100u,
                 pmax * 125u % 100u);
    }
#endif
    if (!ADV_PER_SET &&
        (CONFIG_AURACAST_TX_BENCH_ADV_OFFSET_MS || CONFIG_AURACAST_TX_BENCH_ADV_RANGE_MS)) {
        ESP_LOGW(TAG, "BENCH: set %u ext adv %u..%u ms, periodic %u..%u ms", instance,
                 CONFIG_AURACAST_EXT_ADV_INTERVAL_MS + adv_off,
                 CONFIG_AURACAST_EXT_ADV_INTERVAL_MS + adv_off + CONFIG_AURACAST_TX_BENCH_ADV_RANGE_MS,
                 CONFIG_AURACAST_PA_INTERVAL_MS + adv_off,
                 CONFIG_AURACAST_PA_INTERVAL_MS + adv_off + CONFIG_AURACAST_TX_BENCH_ADV_RANGE_MS);
    }
    rc = ble_gap_periodic_adv_configure(instance, &pp);
    if (rc) {
        ESP_LOGE(TAG, "periodic adv configure(%u) failed %d", instance, rc);
        return ESP_FAIL;
    }

    uint16_t base_len = 0;
    esp_err_t err = base_data_set(instance, false, &base_len);
    if (err) {
        return err;
    }
    rc = ble_gap_periodic_adv_start(instance);
    if (rc == 0) {
        rc = ble_gap_ext_adv_start(instance, 0, 0);
    }
    if (rc) {
        ESP_LOGE(TAG, "adv start(%u) failed %d", instance, rc);
        return ESP_FAIL;
    }

    esp_ble_audio_bap_broadcast_adv_info_t info = {
        .adv_handle = instance,
        .addr_type = own.type,
        .sid = instance,
    };
    memcpy(info.addr, own.val, sizeof info.addr);
    if (esp_ble_audio_bap_broadcast_adv_add(&info) != ESP_OK) {
        ESP_LOGE(TAG, "broadcast adv add(%u) failed", instance);
        return ESP_FAIL;
    }
    s.adv_added[instance] = true;
    const slot_t *first = &s.slots[s.plan[instance].first_slot];
    ESP_LOGI(TAG, "advertising \"%s\" id 0x%06" PRIx32 " on set %u (ext %d, BASE %u octets), %s %02X:%02X:%02X:%02X:%02X:%02X",
             big_name(instance), first->cfg.broadcast_id, instance, ext_len, base_len,
             own.type == BLE_ADDR_RANDOM ? "random" : "public", own.val[5], own.val[4], own.val[3], own.val[2],
             own.val[1], own.val[0]);
    /* Best-practice line for the bench (research M4, M5, M8): the BASE against one AUX_SYNC_IND, the
     * allocation and the presentation delay this broadcast announces. */
    ESP_LOGI(TAG, "BASE(%u) %u of %u octets (one AUX_SYNC_IND%s), allocation %s, presentation delay %" PRIu32
                  " us, no Immediate Rendering",
             instance, base_len, (unsigned)bcast_lay_base_budget(true, first->cfg.encrypted),
             first->cfg.encrypted ? ", encrypted" : "", alloc_name(instance), s.preset->qos.pd);
    log_adv_intervals(instance, ep.itvl_min * 625u, ep.itvl_max * 625u, pp.itvl_min * 1250u, pp.itvl_max * 1250u);
    return ESP_OK;
}

static void adv_stop(uint8_t instance)
{
    if (!s.adv_active[instance]) {
        return;
    }
    if (s.adv_added[instance]) {
        esp_ble_audio_bap_broadcast_adv_info_t info = {.adv_handle = instance, .sid = instance};
        esp_ble_audio_bap_broadcast_adv_delete(&info);
        s.adv_added[instance] = false;
    }
    ble_gap_periodic_adv_stop(instance);
    ble_gap_ext_adv_stop(instance);
    ble_gap_ext_adv_remove(instance);
    s.adv_active[instance] = false;
}

/* ------------------------------------------------------------------------- */
/* Sources                                                                    */
/* ------------------------------------------------------------------------- */

/* The preset's codec configuration with this language and pi_len octets of Program_Info (the BASE
 * budget, bcast_lay_base_fit_bis()); data/meta are the caller's arrays (ESP-BLE-AUDIO keeps pointers). */
static esp_err_t codec_prepare(esp_ble_audio_codec_cfg_t *codec, uint8_t *data, uint8_t *meta, const char *lang,
                               const char *pi, size_t pi_len, bcast_alloc_t alloc)
{
    /* bcast_alloc_t -> Audio_Channel_Allocation (BCAST_ALLOC_NONE: the LTV is left out). */
    static const uint32_t k_loc[] = {
        [BCAST_ALLOC_MONO] = ESP_BLE_AUDIO_LOCATION_MONO_AUDIO,
        [BCAST_ALLOC_FL] = ESP_BLE_AUDIO_LOCATION_FRONT_LEFT,
        [BCAST_ALLOC_FR] = ESP_BLE_AUDIO_LOCATION_FRONT_RIGHT,
        [BCAST_ALLOC_FC] = ESP_BLE_AUDIO_LOCATION_FRONT_CENTER,
        [BCAST_ALLOC_FLFR] = ESP_BLE_AUDIO_LOCATION_FRONT_LEFT | ESP_BLE_AUDIO_LOCATION_FRONT_RIGHT,
    };
    const esp_ble_audio_codec_cfg_t *base = &s.preset->codec_cfg;
    if (base->data_len > CONFIG_BT_AUDIO_CODEC_CFG_MAX_DATA_SIZE ||
        base->meta_len > CONFIG_BT_AUDIO_CODEC_CFG_MAX_METADATA_SIZE) {
        return ESP_ERR_INVALID_SIZE;
    }
    *codec = *base;
    memcpy(data, base->data, base->data_len);
    memcpy(meta, base->meta, base->meta_len);
    codec->data = data;
    codec->meta = meta;
#if CONFIG_AURACAST_TX_MONO_AS_OMITTED
    /* Mono the SIG way: no Audio_Channel_Allocation LTV at all (the presets always write one). */
    codec->data_len = bcast_lay_ltv_remove(data, base->data_len, 0x03);
#endif
    /* One allocation setting per broadcast (bcast_set_allocation); a stereo pair keeps its FL / FR BIS. */
    if (BIS_PER_SLOT == 1 && alloc != BCAST_ALLOC_BUILD && (unsigned)alloc < sizeof k_loc / sizeof k_loc[0]) {
        codec->data_len = bcast_lay_alloc_apply(data, codec->data_len, CONFIG_BT_AUDIO_CODEC_CFG_MAX_DATA_SIZE,
                                                alloc != BCAST_ALLOC_NONE, k_loc[alloc]);
    }

    esp_err_t err = esp_ble_audio_codec_cfg_meta_set_language(codec, (const uint8_t *)lang);
    if (err == ESP_OK && pi_len > 0) {
        err = esp_ble_audio_codec_cfg_meta_set_program_info(codec, (const uint8_t *)pi, pi_len);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "metadata does not fit (raise BT_AUDIO_CODEC_CFG_MAX_METADATA_SIZE)");
        return err;
    }
    /* Research M8: never the Immediate Rendering flag on film audio (receivers keep the fixed delay). */
    codec->meta_len = bcast_lay_ltv_remove(meta, codec->meta_len, AM_MD_IMMEDIATE_RENDERING);
    return ESP_OK;
}

/* Bench receiver-test texts (Kconfig: AURACAST_TX_BENCH_SUBGROUP_LABELS, _PI_ISO639, _ASCII_LABELS) for
 * version idx: slots 0..3, mirrors 4..5. */
static void bench_texts(char lang[4], char pi[BCAST_PROGRAM_INFO_MAX + 1], int idx)
{
#if CONFIG_AURACAST_TX_BENCH_SUBGROUP_LABELS
    /* Board A, and board B of a two-board test (AURACAST_TX_BENCH_BOARD_B): all languages distinct. */
    static const char *const k_lang[2][BCAST_MAX_SLOTS + MIRROR_MAX] = {
        {"eng", "ell", "deu", "fra", "ita", "spa"},
        {"ita", "spa", "tur", "kor", "por", "nld"},
    };
    static const char *const k_pi[2][BCAST_MAX_SLOTS + MIRROR_MAX] = {
        {"1 English", "2 Ελληνικά", "3 Deutsch", "4 Français", "5 Italiano", "6 Español"},
        {"1 Italiano", "2 Español", "3 Türkçe", "4 한국어", "5 Português", "6 Nederlands"},
    };
    memcpy(lang, k_lang[BOARD_B][idx], 4);
    strcpy(pi, k_pi[BOARD_B][idx]);
#endif
#if CONFIG_AURACAST_TX_BENCH_PI_ISO639
    strcpy(pi, lang); /* the ISO 639-3 code as the only Program_Info text */
#endif
#if CONFIG_AURACAST_TX_BENCH_ASCII_LABELS
    char ascii[BCAST_PROGRAM_INFO_MAX + 1];
    bcast_lay_ascii_program_info(lang, pi, ascii, sizeof ascii);
    strcpy(pi, ascii);
#endif
}

/* The subgroups of broadcast b in BIG order: its slots, then its mirrors, each with the Program_Info
 * it carries in the BASE and that text's length after the BASE budget. */
typedef struct {
    int n_slots;
    int n_mirrors;
    int sg_slot[BCAST_MAX_SLOTS]; /* the slot each slot subgroup carries */
    int mir[MIRROR_MAX];          /* the mirrors of this broadcast */
    const char *lang[BCAST_MAX_SLOTS + MIRROR_MAX];
    const char *pi[BCAST_MAX_SLOTS + MIRROR_MAX];
    uint8_t pi_len[BCAST_MAX_SLOTS + MIRROR_MAX];
} big_sg_t;

static esp_err_t big_subgroups(uint8_t b, big_sg_t *g)
{
    /* One task at a time (start, relabel): the ASCII-safe copies live here. */
    static char pi_ascii[BCAST_MAX_SLOTS + MIRROR_MAX][BCAST_PROGRAM_INFO_MAX + 1];
    int first_slot = s.plan[b].first_slot;
    int n_slots = s.plan[b].n_slots;

    memset(g, 0, sizeof *g);
    g->n_slots = n_slots;
    for (int m = 0; m < MIRROR_BIS; m++) {
        if (m % s.n_bigs == b) {
            g->mir[g->n_mirrors++] = m;
        }
    }
    for (int i = 0; i < n_slots; i++) {
        g->sg_slot[i] = first_slot + (LAYOUT_IS_SUBGROUPS ? (i + SUBGROUP_ROTATE) % n_slots : i);
        g->lang[i] = s.slots[g->sg_slot[i]].cfg.lang;
        g->pi[i] = s.slots[g->sg_slot[i]].cfg.program_info;
    }
    for (int j = 0; j < g->n_mirrors; j++) {
        mirror_t *mi = &s.mirrors[g->mir[j]];
        mi->src = first_slot + j % n_slots;
        memcpy(mi->lang, s.slots[mi->src].cfg.lang, sizeof mi->lang); /* the slot's texts unless relabelled */
        strcpy(mi->pi, s.slots[mi->src].cfg.program_info);
        bench_texts(mi->lang, mi->pi, BCAST_MAX_SLOTS + g->mir[j]);
        g->lang[n_slots + j] = mi->lang;
        g->pi[n_slots + j] = mi->pi;
    }
    int n_sg = n_slots + g->n_mirrors;
    if (PI_ASCII_BASE) {
        for (int i = 0; i < n_sg; i++) {
            bcast_lay_pi_ascii_safe(g->lang[i], g->pi[i], pi_ascii[i], sizeof pi_ascii[i]);
            g->pi[i] = pi_ascii[i];
        }
    }
    size_t budget = bcast_lay_base_budget(BASE_SINGLE_PDU, big_encrypted(b));
    if (!bcast_lay_base_fit_bis((unsigned)n_sg, g->pi, g->pi_len, BIS_PER_SLOT, budget)) {
        ESP_LOGE(TAG, "source %u: %d subgroups do not fit one BASE (%u octets)", b, n_sg, (unsigned)budget);
        return ESP_ERR_INVALID_SIZE;
    }
    for (int i = 0; i < n_slots; i++) {
        if (g->pi_len[i] < strlen(g->pi[i])) {
            ESP_LOGW(TAG, "slot %d: Program_Info shortened to %u octets in the BASE", g->sg_slot[i], g->pi_len[i]);
        }
    }
    return ESP_OK;
}

static esp_err_t source_create(uint8_t b)
{
    esp_ble_audio_bap_broadcast_source_subgroup_param_t sub[BCAST_MAX_SLOTS + MIRROR_MAX];
    esp_ble_audio_bap_broadcast_source_stream_param_t spm[MIRROR_MAX];
    esp_ble_audio_bap_broadcast_source_stream_param_t sp[BCAST_MAX_SLOTS][2];
    esp_ble_audio_bap_broadcast_source_param_t cp = {0};
    big_sg_t g;

    esp_err_t err = big_subgroups(b, &g);
    if (err) {
        return err;
    }
    for (int i = 0; i < g.n_slots; i++) {
        slot_t *sl = &s.slots[g.sg_slot[i]];
        if (SUBGROUP_ROTATE != 0) {
            ESP_LOGW(TAG, "BENCH: subgroup %d (BIS %d) carries slot %d (%s)", i + 1, i + 1, g.sg_slot[i], sl->cfg.lang);
        }
        err = codec_prepare(&sl->codec, sl->codec_data, sl->codec_meta, g.lang[i], g.pi[i], g.pi_len[i], s.alloc[b]);
        if (err) {
            return err;
        }
        sp[i][0] = (esp_ble_audio_bap_broadcast_source_stream_param_t){
            .stream = &sl->stream,
            .data = BIS_PER_SLOT == 2 ? k_bis_fl : NULL,
            .data_len = BIS_PER_SLOT == 2 ? sizeof k_bis_fl : 0,
        };
        sp[i][1] = (esp_ble_audio_bap_broadcast_source_stream_param_t){
            .stream = &sl->stream_r,
            .data = k_bis_fr,
            .data_len = sizeof k_bis_fr,
        };
        sub[i] = (esp_ble_audio_bap_broadcast_source_subgroup_param_t){
            .params_count = BIS_PER_SLOT,
            .params = sp[i],
            .codec_cfg = &sl->codec,
        };
        esp_ble_audio_bap_stream_cb_register(&sl->stream, &stream_ops);
        if (BIS_PER_SLOT == 2) {
            esp_ble_audio_bap_stream_cb_register(&sl->stream_r, &stream_ops);
        }
    }
    for (int j = 0; j < g.n_mirrors; j++) {
        mirror_t *mi = &s.mirrors[g.mir[j]];
        int k = g.n_slots + j;
        err = codec_prepare(&mi->codec, mi->codec_data, mi->codec_meta, g.lang[k], g.pi[k], g.pi_len[k], s.alloc[b]);
        if (err) {
            return err;
        }
        spm[j] = (esp_ble_audio_bap_broadcast_source_stream_param_t){.stream = &mi->stream};
        sub[k] = (esp_ble_audio_bap_broadcast_source_subgroup_param_t){
            .params_count = 1,
            .params = &spm[j],
            .codec_cfg = &mi->codec,
        };
        esp_ble_audio_bap_stream_cb_register(&mi->stream, &stream_ops);
    }
    const slot_t *first = &s.slots[s.plan[b].first_slot];
    cp.params_count = (size_t)(g.n_slots + g.n_mirrors);
    cp.params = sub;
    cp.qos = &s.preset->qos;
    cp.packing = ESP_BLE_ISO_PACKING_SEQUENTIAL;
    cp.encryption = first->cfg.encrypted;
    if (first->cfg.encrypted) {
        memcpy(cp.broadcast_code, first->cfg.broadcast_code, sizeof cp.broadcast_code);
    }
    err = esp_ble_audio_bap_broadcast_source_create(&cp, &s.sources[b]);
    if (err) {
        ESP_LOGE(TAG, "source %u create failed %d", b, err);
    }
    return err;
}

/* True when slot i is carried by broadcast b. */
static bool slot_in_big(int i, uint8_t b)
{
    return i >= s.plan[b].first_slot && i < s.plan[b].first_slot + s.plan[b].n_slots;
}

/* Create broadcast b's source, start its advertising and its BIG. */
static esp_err_t big_start(uint8_t b)
{
    for (int i = 0; i < s.cfg.slot_count; i++) {
        if (slot_in_big(i, b)) {
            audio_ring_flush(&s.slots[i].queue);
            s.slots[i].st.state = BCAST_STATE_STARTING;
        }
    }
    esp_err_t err = source_create(b);
    if (err == ESP_OK) {
        err = adv_start(b);
    }
    if (err == ESP_OK) {
        err = esp_ble_audio_bap_broadcast_source_start(s.sources[b], b);
        s.src_started[b] = err == ESP_OK;
    }
    return err;
}

/* Stop and delete broadcast b (BIG, source, advertising set); the board's other broadcast stays. */
static void big_stop(uint8_t b)
{
    if (s.sources[b] != NULL) {
        /* Only a started source is stopped: stopping one that was only created is an invalid
         * state for the stack ('LEA_LIB: BapBsrcStopInvState' on the bench, 2026-10-22). */
        xSemaphoreTake(s.stopped_sem, 0);
        if (s.src_started[b] && esp_ble_audio_bap_broadcast_source_stop(s.sources[b]) == ESP_OK &&
            xSemaphoreTake(s.stopped_sem, pdMS_TO_TICKS(STOP_TIMEOUT_MS)) != pdTRUE) {
            ESP_LOGW(TAG, "source %u: no stopped event within %d ms", b, STOP_TIMEOUT_MS);
        }
        esp_ble_audio_bap_broadcast_source_delete(s.sources[b]);
        s.sources[b] = NULL;
    }
    s.src_started[b] = false;
    adv_stop(b);
    for (int m = 0; m < MIRROR_BIS; m++) {
        if (m % (s.n_bigs ? s.n_bigs : 1) == b) {
            s.mirrors[m].started = false;
        }
    }
    for (int i = 0; i < s.cfg.slot_count; i++) {
        if (b < s.n_bigs && slot_in_big(i, b)) {
            s.slots[i].started = false;
            s.slots[i].started_r = false;
            if (s.slots[i].st.state != BCAST_STATE_ERROR) {
                s.slots[i].st.state = BCAST_STATE_IDLE;
            }
        }
    }
}

/* Stop and delete whatever bcast_start() created (also its rollback, so on_air never shows true
 * for a start that failed). */
static void teardown(void)
{
    s.on_air = false;
    for (int i = 0; i < BCAST_LAY_MAX_BIGS; i++) {
        big_stop((uint8_t)i);
    }
    if (s.tick_running) {
        k_work_cancel_delayable(&s.tick);
        s.tick_running = false;
    }
    for (int m = 0; m < MIRROR_MAX; m++) {
        s.mirrors[m].started = false;
    }
    for (int i = 0; i < s.cfg.slot_count; i++) {
        s.slots[i].started = false;
        s.slots[i].started_r = false;
        if (s.slots[i].st.state != BCAST_STATE_ERROR) {
            s.slots[i].st.state = BCAST_STATE_IDLE;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Live relabel, channel map                                                  */
/* ------------------------------------------------------------------------- */

/* New texts of broadcast b on air (its slots' configurations already hold them): the BASE metadata of
 * every subgroup, the periodic and the extended advertising data, all without stopping the BIG.
 * Any error: the caller restarts this one broadcast. */
static esp_err_t big_relabel_live(uint8_t b)
{
    static uint8_t new_meta[BCAST_MAX_SLOTS + MIRROR_MAX][CONFIG_BT_AUDIO_CODEC_CFG_MAX_METADATA_SIZE];
    static uint8_t tmp_data[CONFIG_BT_AUDIO_CODEC_CFG_MAX_DATA_SIZE];
    size_t new_len[BCAST_MAX_SLOTS + MIRROR_MAX];
    const uint8_t *want[BCAST_MAX_SLOTS + MIRROR_MAX];
    esp_ble_audio_codec_cfg_t *own[BCAST_MAX_SLOTS + MIRROR_MAX];
    big_sg_t g;

    if (s.sources[b] == NULL || !s.src_started[b]) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = big_subgroups(b, &g);
    if (err) {
        return err;
    }
    int n_sg = g.n_slots + g.n_mirrors;
    for (int i = 0; i < n_sg; i++) {
        esp_ble_audio_codec_cfg_t tmp;
        own[i] = i < g.n_slots ? &s.slots[g.sg_slot[i]].codec : &s.mirrors[g.mir[i - g.n_slots]].codec;
        err = codec_prepare(&tmp, tmp_data, new_meta[i], g.lang[i], g.pi[i], g.pi_len[i], s.alloc[b]);
        if (err) {
            return err;
        }
        new_len[i] = tmp.meta_len;
        want[i] = new_meta[i];
    }
    /* The documented call: checks that the source streams, and writes ONE metadata into every subgroup
     * (Zephyr's update_metadata). Its buffer is kept, in case the stack keeps the pointer. */
    memcpy(s.live_meta[b], new_meta[0], new_len[0]);
    err = esp_ble_audio_bap_broadcast_source_update_metadata(s.sources[b], s.live_meta[b], new_len[0]);
    if (err) {
        ESP_LOGW(TAG, "source %u: update_metadata failed %d", b, err);
        return err;
    }
    /* ESP-BLE-AUDIO keeps the subgroups' codec configurations as pointers to ours (see slot_t): every
     * subgroup gets its own metadata back. Whether the stack really builds the BASE from them is
     * checked below, byte for byte. */
    for (int i = 0; i < n_sg; i++) {
        memcpy(own[i]->meta, new_meta[i], new_len[i]);
        own[i]->meta_len = new_len[i];
    }
    const uint8_t *base;
    uint16_t base_len;
    err = base_get(b, &base, &base_len);
    if (err) {
        return err;
    }
    int bad = bcast_lay_base_check(base, base_len, (unsigned)n_sg, want, new_len);
    if (bad != 0) {
        ESP_LOGW(TAG, "source %u: the rebuilt BASE does not carry the new metadata (subgroup %d)", b, bad);
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (base_len + 2u > BCAST_LAY_PER_ADV_LIVE_MAX) {
        ESP_LOGW(TAG, "source %u: BASE %u octets is too long for an on-air update", b, base_len);
        return ESP_ERR_INVALID_SIZE;
    }
    uint16_t set_len = 0;
    err = base_data_set(b, true, &set_len);
    if (err) {
        return err;
    }
    int ext_len = ext_data_set(b, true);
    if (ext_len < 0) {
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "broadcast %u relabelled on air, BIG not stopped: \"%s\", BASE %u of %u octets, ext %d octets", b,
             big_name(b), set_len, (unsigned)bcast_lay_base_budget(true, big_encrypted(b)), ext_len);
    return ESP_OK;
}

/* Restart only broadcast b (its listeners re-join; the board's other broadcast stays on air). */
static esp_err_t big_restart(uint8_t b)
{
    big_stop(b);
    esp_err_t err = big_start(b);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "broadcast %u: restart failed (%d)", b, err);
        big_stop(b);
        for (int i = 0; i < s.cfg.slot_count; i++) {
            if (slot_in_big(i, b)) {
                s.slots[i].st.state = BCAST_STATE_ERROR;
            }
        }
    } else {
        ESP_LOGW(TAG, "broadcast %u restarted with its new texts (the other broadcast stayed on air)", b);
    }
    return err;
}

/* The channel map before the advertising and the BIGs start (HCI LE Set Host Channel Classification;
 * at least 1 s between two of them). Sent only when it differs from the controller's. */
static void chan_map_apply(void)
{
    char txt[96];
    uint8_t all[BCAST_CHAN_MAP_LEN];
    bcast_lay_chan_map_all(all);
    const uint8_t *now = s.chmap_sent_once ? s.chmap_sent : all;
    unsigned used = bcast_lay_chan_map_used(s.chmap);
    bcast_lay_chan_map_describe(s.chmap, txt, sizeof txt);
    if (memcmp(now, s.chmap, BCAST_CHAN_MAP_LEN) == 0) {
        ESP_LOGI(TAG, "channel map %s (in use%s)", txt, s.chmap_sent_once ? "" : ", controller default");
        return;
    }
    TickType_t since = xTaskGetTickCount() - s.chmap_tick;
    if (s.chmap_sent_once && since < pdMS_TO_TICKS(1000)) {
        vTaskDelay(pdMS_TO_TICKS(1000) - since);
    }
    int rc = ble_hs_hci_set_chan_class(s.chmap);
    s.chmap_tick = xTaskGetTickCount();
    if (rc == 0) {
        memcpy(s.chmap_sent, s.chmap, BCAST_CHAN_MAP_LEN);
        s.chmap_sent_once = true;
    }
    /* Research: keep >= 22 used channels where possible, never fewer than 15. */
    ESP_LOG_LEVEL(rc != 0 || used < 22 ? ESP_LOG_WARN : ESP_LOG_INFO, TAG,
                  "channel map %s, sent before advertising and BIGs (rc %d%s)", txt, rc,
                  used < 15 ? ", fewer than 15 channels" : used < 22 ? ", fewer than 22 channels" : "");
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */

esp_err_t bcast_init(const bcast_init_cfg_t *cfg)
{
    if (cfg == NULL || cfg->slot_count == 0 || cfg->slot_count > MAX_SLOTS_LAYOUT) {
        return ESP_ERR_INVALID_ARG;
    }
    /* The Kconfig bench option wins over the application's choice. */
    const char *want = CONFIG_AURACAST_TX_PRESET_FAMILY[0] != '\0' ? CONFIG_AURACAST_TX_PRESET_FAMILY : cfg->preset;
    const am_preset_t *am = bcast_lay_preset(want, cfg->high_reliability);
    esp_ble_audio_bap_lc3_preset_t *preset = NULL;
    for (size_t i = 0; am != NULL && i < sizeof k_presets / sizeof k_presets[0]; i++) {
        if (strcmp(k_presets[i].name, am->name) == 0) {
            preset = k_presets[i].preset;
        }
    }
    if (preset == NULL || preset->qos.sdu > BCAST_MAX_SDU) {
        ESP_LOGE(TAG, "preset \"%s\" not supported", want ? want : "");
        return ESP_ERR_NOT_SUPPORTED;
    }
#if CONFIG_AURACAST_TX_RTN_OVERRIDE
    preset->qos.rtn = CONFIG_AURACAST_TX_RTN; /* bench option; the preset objects are bcast's own */
#endif
#if CONFIG_AURACAST_TX_LATENCY_OVERRIDE
    preset->qos.latency = CONFIG_AURACAST_TX_LATENCY_MS; /* bench: Max_Transport_Latency of the BIG */
#endif
    if (preset->qos.pd != PRESENTATION_DELAY_US) {
        ESP_LOGW(TAG, "preset %s: presentation delay %" PRIu32 " us set to %u us", am->name, preset->qos.pd,
                 PRESENTATION_DELAY_US);
        preset->qos.pd = PRESENTATION_DELAY_US;
    }

    memset(&s, 0, sizeof s);
    s.cfg = *cfg;
    s.cfg.preset = NULL; /* the caller's string is not kept */
#if CONFIG_AURACAST_TX_BENCH_LAYOUT_SLOTS
    if (s.cfg.slot_count < MAX_SLOTS_LAYOUT) {
        ESP_LOGW(TAG, "BENCH: %u slot(s) instead of the application's %u", MAX_SLOTS_LAYOUT, cfg->slot_count);
        s.cfg.slot_count = MAX_SLOTS_LAYOUT;
    }
#endif
    s.preset = preset;
    s.am = am;
    strcpy(s.group_name, "Auracast Cinema");
    bcast_lay_chan_map_all(s.chmap); /* the controller's own default until bcast_set_channel_map() */
    s.n_bigs = (uint8_t)bcast_lay_plan(s.cfg.slot_count,
                                       LAYOUT_IS_SUBGROUPS ? s.cfg.slot_count : SLOTS_PER_BIG, s.plan);
    if (s.n_bigs == 0) {
        return ESP_ERR_INVALID_ARG;
    }
#if CONFIG_AURACAST_TX_BENCH_ONLY_BIG > 0
    /* Receiver test: only the n-th broadcast goes on air, on advertising set 0 and BIG 0. */
    if (CONFIG_AURACAST_TX_BENCH_ONLY_BIG <= s.n_bigs) {
        s.plan[0] = s.plan[CONFIG_AURACAST_TX_BENCH_ONLY_BIG - 1];
        s.n_bigs = 1;
        ESP_LOGW(TAG, "BENCH: only broadcast %d (slots %u..%u) goes on air", CONFIG_AURACAST_TX_BENCH_ONLY_BIG,
                 s.plan[0].first_slot, s.plan[0].first_slot + s.plan[0].n_slots - 1);
    }
#endif

    for (int i = 0; i < BCAST_MAX_SLOTS; i++) {
        audio_ring_init(&s.slots[i].queue, s.slots[i].queue_mem, sizeof s.slots[i].queue_mem);
    }
    s.sync_sem = xSemaphoreCreateBinary();
    s.stopped_sem = xSemaphoreCreateBinary();
    if (s.sync_sem == NULL || s.stopped_sem == NULL) {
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
    if (xSemaphoreTake(s.sync_sem, pdMS_TO_TICKS(5000)) != pdTRUE) {
        ESP_LOGE(TAG, "NimBLE host did not sync");
        return ESP_ERR_TIMEOUT;
    }
    ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, s.addr_lsb, NULL);
#if CONFIG_AURACAST_TX_AVOID_WIFI_CHANNEL > 0
    /* Bench: keep the BIS hopping out of one Wi-Fi channel (the controller may or may not apply the
     * host classification to its BIGs: the bench measures it). bcast_start() sends it. */
    unsigned used = bcast_lay_wifi_chan_map(CONFIG_AURACAST_TX_AVOID_WIFI_CHANNEL, s.chmap);
    ESP_LOGW(TAG, "BENCH: host channel map avoids Wi-Fi channel %d: %u of 37 LE channels",
             CONFIG_AURACAST_TX_AVOID_WIFI_CHANNEL, used);
#endif

    err = esp_ble_audio_common_init(NULL);
    if (err == ESP_OK) {
        err = esp_ble_audio_bap_broadcast_source_register_cb(&source_cb);
    }
    if (err == ESP_OK) {
        err = esp_ble_audio_common_start(NULL);
    }
    if (err) {
        ESP_LOGE(TAG, "LE Audio init failed %d", err);
        return err;
    }
    k_work_init_delayable(&s.tick, tick_handler);
    /* The prefix up to the layout is matched by tests/hw (console-log-lines): only append. */
    ESP_LOGI(TAG, "ready: %u slot(s), preset %s, layout %s, %u broadcast(s), %" PRIu32 " Hz, %u octets",
             s.cfg.slot_count, s.am->name, LAYOUT_IS_SUBGROUPS ? "subgroups" : "separate BIGs", s.n_bigs,
             s.am->sampling_hz, s.preset->qos.sdu);
    /* All BIS of the board share one radio: over 100 % the controller refuses the BIG. */
    unsigned n_bis = s.cfg.slot_count * BIS_PER_SLOT + MIRROR_BIS;
    unsigned air = bcast_lay_airtime_permille(s.am, s.preset->qos.rtn, n_bis, false);
    if (air > 1000) {
        ESP_LOGE(TAG, "airtime estimate %u.%u %% for %u BIS at RTN %u: the BIG cannot be scheduled "
                      "(lower AURACAST_TX_RTN or the slot count)", air / 10, air % 10, n_bis, s.preset->qos.rtn);
    } else {
        ESP_LOGI(TAG, "airtime estimate %u.%u %% for %u BIS at RTN %u, latency %u ms", air / 10, air % 10,
                 n_bis, s.preset->qos.rtn, s.preset->qos.latency);
    }
    /* Research M10 / bench 2026-10-23: under BIG load a periodic train at the default priority can
     * phase-lock into the BIG events and its broadcast is never found (variant advprio). */
    if (!ADV_PRIO_HIGH) {
        ESP_LOGW(TAG, "advertising scheduling priority is not HIGH (BT_LE_ADV_SCHED_PRIO_HIGH_LEVEL, "
                      "BT_LE_PERIODIC_ADV_SCHED_PRIO_HIGH_LEVEL): receivers may not find a broadcast under BIG load");
    }
    ESP_LOGI(TAG, "practices: presentation delay %" PRIu32 " us, no Immediate Rendering, BASE budget %u octets%s, "
                  "Program_Info %s, advertising priority %s",
             s.preset->qos.pd, (unsigned)bcast_lay_base_budget(BASE_SINGLE_PDU, false),
             BASE_SINGLE_PDU ? " (one AUX_SYNC_IND)" : " (one AD structure)",
             PI_ASCII_BASE ? "ASCII-safe" : PI_ASCII_PBA ? "ASCII-safe in the PBA" : "UTF-8 as given",
             ADV_PRIO_HIGH ? "HIGH" : "default");
    return ESP_OK;
}

/* Receiver-test texts of a slot (bench options; nothing in a show build). */
static void bench_slot_texts(uint8_t slot, bcast_slot_cfg_t *c)
{
    (void)slot;
    (void)c;
#if CONFIG_AURACAST_TX_BENCH_SUBGROUP_LABELS || CONFIG_AURACAST_TX_BENCH_PI_ISO639 || \
    CONFIG_AURACAST_TX_BENCH_ASCII_LABELS
    /* Receiver tests (Kconfig help): the slot's language and Program_Info as the bench wants them. */
    bench_texts(c->lang, c->program_info, slot);
#if CONFIG_AURACAST_TX_BENCH_SUBGROUP_LABELS
    if (!LAYOUT_IS_SUBGROUPS) {
        /* Separate broadcasts: name each after its versions, e.g. "Cinema EN EL" (+ its mirrors). */
        static const char *const k_tags[2][BCAST_MAX_SLOTS + MIRROR_MAX] = {
            {"EN", "EL", "DE", "FR", "IT", "ES"},
            {"IT", "ES", "TR", "KO", "PT", "NL"},
        };
        const char *const *k_tag = k_tags[BOARD_B];
        int big = slot / SLOTS_PER_BIG;
        int n = snprintf(c->name, sizeof c->name, "%.16s", CONFIG_AURACAST_VENUE_NAME);
        for (int j = big * SLOTS_PER_BIG; j < (big + 1) * SLOTS_PER_BIG && j < BCAST_MAX_SLOTS && n > 0 && (size_t)n < sizeof c->name; j++) {
            n += snprintf(c->name + n, sizeof c->name - (size_t)n, " %s", k_tag[j]);
        }
        for (int m = 0; m < MIRROR_BIS && n > 0 && (size_t)n < sizeof c->name; m++) {
            if (m % LAYOUT_BIGS == big) {
                n += snprintf(c->name + n, sizeof c->name - (size_t)n, " %s", k_tag[BCAST_MAX_SLOTS + m]);
            }
        }
    }
#endif
    ESP_LOGW(TAG, "BENCH: slot %u texts \"%s\" %s \"%s\" (receiver test)", slot, c->name, c->lang,
             c->program_info);
#endif
}

/* The text fields of a slot configuration are what bcast accepts: Broadcast_Name per PBP (4..32
 * characters of UTF-8, no control characters; our storage limit is 32 octets), an ISO 639-3 code,
 * Program_Info valid UTF-8 within BCAST_PROGRAM_INFO_MAX. */
static bool slot_texts_valid(const bcast_slot_cfg_t *cfg)
{
    size_t pi = strnlen(cfg->program_info, sizeof cfg->program_info);
    return strnlen(cfg->name, sizeof cfg->name) <= BCAST_NAME_MAX && am_broadcast_name_valid(cfg->name) &&
           am_language_valid(cfg->lang) && pi <= BCAST_PROGRAM_INFO_MAX &&
           am_utf8_valid((const uint8_t *)cfg->program_info, pi);
}

esp_err_t bcast_set_slot(uint8_t slot, const bcast_slot_cfg_t *cfg)
{
    if (slot >= s.cfg.slot_count || cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s.on_air) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Broadcast_Name: 4..32 characters (PBP); our wire/storage limit is 32 bytes. */
    if (strnlen(cfg->name, sizeof cfg->name) > BCAST_NAME_MAX || !am_broadcast_name_valid(cfg->name) ||
        !am_language_valid(cfg->lang) || cfg->broadcast_id == 0 || cfg->broadcast_id >= 0xffffff) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strnlen(cfg->program_info, sizeof cfg->program_info) > BCAST_PROGRAM_INFO_MAX) {
        return ESP_ERR_INVALID_ARG; /* not terminated */
    }
    s.slots[slot].cfg = *cfg;
    s.slots[slot].configured = true;
    bench_slot_texts(slot, &s.slots[slot].cfg);
    return ESP_OK;
}

esp_err_t bcast_set_group_name(const char *name)
{
    size_t n = name ? strlen(name) : 0;
    if (n > BCAST_NAME_MAX || !am_broadcast_name_valid(name)) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(s.group_name, name, n + 1);
    return ESP_OK;
}

esp_err_t bcast_set_silence_frame(const uint8_t *frame, uint16_t len)
{
    if (frame == NULL || len > sizeof s.silence) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(s.silence, frame, len);
    return ESP_OK;
}

esp_err_t bcast_start(void)
{
    if (s.on_air) {
        return ESP_OK;
    }
    for (int i = 0; i < s.cfg.slot_count; i++) {
#if CONFIG_AURACAST_TX_BENCH_LAYOUT_SLOTS
        if (!s.slots[i].configured && i > 0 && s.slots[0].configured) {
            /* A slot the application does not know: slot 0's settings, its own Broadcast_ID. */
            bcast_slot_cfg_t c = s.slots[0].cfg;
            uint8_t addr[6];
            bcast_get_address(addr);
            c.broadcast_id = am_broadcast_id_derive(addr, (uint8_t)i);
            if (bcast_set_slot((uint8_t)i, &c) != ESP_OK) {
                return ESP_ERR_INVALID_STATE;
            }
        }
#endif
        if (!s.slots[i].configured) {
            return ESP_ERR_INVALID_STATE;
        }
    }
    /* Before any advertising set or BIG exists, so both use it from their first event. */
    chan_map_apply();
    esp_err_t err = ESP_OK;
    for (uint8_t b = 0; b < s.n_bigs && err == ESP_OK; b++) {
        err = big_start(b);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "start failed (%d), rolling back", err);
        teardown();
        for (int i = 0; i < s.cfg.slot_count; i++) {
            s.slots[i].st.state = BCAST_STATE_ERROR;
        }
        return err;
    }
    s.on_air = true;
    return ESP_OK;
}

esp_err_t bcast_stop(void)
{
    if (!s.on_air) {
        return ESP_OK;
    }
    teardown();
    return ESP_OK;
}

bool bcast_on_air(void)
{
    return s.on_air;
}

bool bcast_push_frame(uint8_t slot, const uint8_t *sdu, uint16_t len)
{
    if (slot >= s.cfg.slot_count || len != s.preset->qos.sdu) {
        return false;
    }
    return audio_ring_write_all(&s.slots[slot].queue, sdu, len);
}

uint32_t bcast_queued_frames(uint8_t slot)
{
    if (slot >= s.cfg.slot_count) {
        return 0;
    }
    return (uint32_t)(audio_ring_level(&s.slots[slot].queue) / s.preset->qos.sdu);
}

uint16_t bcast_sdu_octets(void)
{
    return s.preset->qos.sdu;
}

uint32_t bcast_sample_rate_hz(void)
{
    return s.am != NULL ? s.am->sampling_hz : 24000;
}

uint32_t bcast_frame_duration_us(void)
{
    return s.preset->qos.interval;
}

uint8_t bcast_slot_count(void)
{
    return s.cfg.slot_count;
}

/* What the controller really scheduled for the slot's BIS (HCI LE Create BIG Complete), logged from
 * the caller's task: esp_ble_iso_chan_get_info() takes the host lock, which a stream callback may hold. */
static void log_big_info(slot_t *sl)
{
    esp_ble_iso_info_t info;
    if (sl->stream.iso == NULL || esp_ble_iso_chan_get_info(sl->stream.iso, &info) != ESP_OK) {
        ESP_LOGW(TAG, "BIG info of slot %d not available", (int)(sl - s.slots));
        return;
    }
    const esp_ble_iso_broadcaster_info_t *b = &info.broadcaster;
    unsigned iso_us = info.iso_interval * 1250u;
    unsigned tx_per_pdu = b->bn ? info.max_subevent / b->bn : 0;
    /* One sub-event: the PDU at LE 2M ((max_pdu + 11) x 4 us) plus 150 us spacing (tools/airtime). */
    unsigned sub_us = (b->max_pdu + 11u) * 4u + 150u;
    unsigned n_bis = s.cfg.slot_count * BIS_PER_SLOT + MIRROR_BIS;
    unsigned air = iso_us ? (unsigned)((uint64_t)n_bis * info.max_subevent * sub_us * 1000u / iso_us) : 0;
    /* A PDU longer than the SDU carries the framing header: the controller chose framed PDUs. */
    bool framed = b->max_pdu > s.preset->qos.sdu || iso_us != s.preset->qos.interval;
    /* Fewer transmissions than asked: the BIG is on air with less protection than the preset says. */
    bool short_of_rtn = tx_per_pdu < s.preset->qos.rtn + 1u;
    esp_log_level_t lvl = short_of_rtn ? ESP_LOG_ERROR : ESP_LOG_INFO;
    ESP_LOG_LEVEL(lvl, TAG,
                  "BIG %u BIS %u (slot %d): ISO interval %u us, NSE %u, BN %u, IRC %u, PTO %" PRIu32
                  ", max PDU %u (%s), PHY %u, sync delay %" PRIu32 " us, latency %" PRIu32
                  " us (max %u ms); %u tx per PDU (RTN asked %u%s); %u BIS ~%u.%u %% airtime",
                  b->big_handle, b->bis_number, (int)(sl - s.slots), iso_us, info.max_subevent, b->bn, b->irc,
                  b->pto, b->max_pdu, framed ? "framed" : "unframed", b->phy, b->sync_delay, b->latency,
                  s.preset->qos.latency, tx_per_pdu, s.preset->qos.rtn, short_of_rtn ? ", FEWER" : "", n_bis,
                  air / 10, air % 10);
}

void bcast_get_stats(uint8_t slot, bcast_stats_t *out)
{
    if (slot < s.cfg.slot_count && s.slots[slot].info_pending) {
        s.slots[slot].info_pending = false;
        log_big_info(&s.slots[slot]);
    }
    if (slot < s.cfg.slot_count && out) {
        *out = s.slots[slot].st;
    }
}

void bcast_get_address(uint8_t addr_msb_first[6])
{
    for (int i = 0; i < 6; i++) {
        addr_msb_first[i] = s.addr_lsb[5 - i];
    }
}

uint8_t bcast_layout_max_slots(void)
{
    return MAX_SLOTS_LAYOUT;
}

uint8_t bcast_big_count(void)
{
    return s.n_bigs;
}

const char *bcast_preset_name(void)
{
    return s.am != NULL ? s.am->name : "";
}

/* ---- Additions 2026-10-24: live relabel, allocation per broadcast, channel map ---------------- */

esp_err_t bcast_update_slot_labels(uint8_t slot, const bcast_slot_cfg_t *cfg)
{
    if (slot >= s.cfg.slot_count || cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s.on_air) {
        return ESP_ERR_INVALID_STATE;
    }
    const bcast_slot_cfg_t *cur = &s.slots[slot].cfg;
    if (cfg->broadcast_id != cur->broadcast_id || cfg->encrypted != cur->encrypted ||
        (cfg->encrypted && memcmp(cfg->broadcast_code, cur->broadcast_code, sizeof cfg->broadcast_code) != 0) ||
        !slot_texts_valid(cfg)) {
        return ESP_ERR_INVALID_ARG;
    }
    bcast_slot_cfg_t *c = &s.slots[slot].cfg;
    memcpy(c->name, cfg->name, sizeof c->name);
    memcpy(c->lang, cfg->lang, sizeof c->lang);
    memcpy(c->program_info, cfg->program_info, sizeof c->program_info);
    bench_slot_texts(slot, c);

    int big = -1;
    for (uint8_t b = 0; b < s.n_bigs; b++) {
        if (slot_in_big(slot, b)) {
            big = b;
        }
    }
    if (big < 0) {
        return ESP_OK; /* not on air in this build (bench AURACAST_TX_BENCH_ONLY_BIG): kept for later starts */
    }
    esp_err_t err = big_relabel_live((uint8_t)big);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "slot %u relabelled on air: \"%s\" %s \"%s\"", slot, c->name, c->lang, c->program_info);
        return ESP_OK;
    }
    /* Never both broadcasts: only this one restarts, with the new texts. */
    ESP_LOGW(TAG, "slot %u: no update in place (%s), restarting broadcast %d only", slot, esp_err_to_name(err), big);
    return big_restart((uint8_t)big);
}

esp_err_t bcast_set_allocation(uint8_t big, bcast_alloc_t alloc)
{
    if (big >= s.n_bigs || (unsigned)alloc > BCAST_ALLOC_FLFR) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s.on_air) {
        return ESP_ERR_INVALID_STATE;
    }
    if (BIS_PER_SLOT == 2 && alloc != BCAST_ALLOC_BUILD) {
        ESP_LOGW(TAG, "broadcast %u: allocation ignored (stereo pairs carry FL and FR)", big);
    }
    s.alloc[big] = alloc;
    return ESP_OK;
}

bcast_alloc_t bcast_get_allocation(uint8_t big)
{
    return big < BCAST_LAY_MAX_BIGS ? s.alloc[big] : BCAST_ALLOC_BUILD;
}

esp_err_t bcast_set_channel_map(const uint8_t map[BCAST_CHAN_MAP_LEN])
{
    uint8_t m[BCAST_CHAN_MAP_LEN];
    if (s.sync_sem == NULL || s.on_air) {
        return ESP_ERR_INVALID_STATE; /* before bcast_init(), or on air (never changed on air) */
    }
    if (map == NULL) {
        bcast_lay_chan_map_all(m);
    } else {
        memcpy(m, map, sizeof m);
        m[4] &= 0x1Fu; /* 37 channels: bits 37..39 are not channels */
    }
    if (bcast_lay_chan_map_used(m) < BCAST_CHAN_MAP_MIN_USED) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(s.chmap, m, sizeof m);
    return ESP_OK;
}

uint8_t bcast_get_channel_map(uint8_t map[BCAST_CHAN_MAP_LEN])
{
    uint8_t all[BCAST_CHAN_MAP_LEN];
    const uint8_t *m = s.sync_sem != NULL ? s.chmap : all;
    if (s.sync_sem == NULL) {
        bcast_lay_chan_map_all(all);
    }
    if (map != NULL) {
        memcpy(map, m, BCAST_CHAN_MAP_LEN);
    }
    return (uint8_t)bcast_lay_chan_map_used(m);
}
