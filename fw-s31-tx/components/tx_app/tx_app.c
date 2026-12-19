/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_app — configuration, control link and supervision for fw-s31-tx.
 *
 * Rules from the study that shape this file:
 *  - the broadcast never stops by itself; losing the P4 link changes nothing (p.36);
 *  - no flash (NVS) writes while on air (p.32) — settings are persisted only right after the
 *    broadcast was stopped for a reconfiguration;
 *  - restart comes back with the same Broadcast_ID, names and address (IDs are derived from the
 *    public BT address, names come from NVS) (p.36);
 *  - show mode locks the configuration (p.37), except the names, program info and languages of the
 *    slots and the TDM slot that feeds each, which follow each film between films (U16; the rules
 *    are in tx_rules.h).
 *
 * Must-haves of 2026-10-24 (research s31-auracast-20261024, transmitter-best-practices.md):
 *  - every slot the broadcast layout carries (bcast_layout_max_slots(): 4 in Option A) is named and
 *    stored, and in TDM builds fed from the TDM slot the P4 picks (SET_BROADCAST i2s_channel);
 *  - a new image is confirmed only once every slot is on air and sending, whichever start attempt
 *    gets there; one that does not get there in time is rolled back (M11);
 *  - one transmit power for advertising and the BIGs, at most the regulatory ceiling (M13);
 *  - EVENT messages to the P4 (tx_events.h) for input, encoder, broadcast and image changes (M12);
 *  - language codes go into the BASE as ISO 639-3 (M3).
 *
 * Chain fixes of 2026-10-24 (bench series 2, image be39a31c):
 *  - transmit power through the per-handle API only (the legacy ADV call fails on the S31), set
 *    again per advertising set (and BIS, once bcast exposes the handles) after every start, and read
 *    back once on air: the boot log line "TX power in use:" is what the controller really uses;
 *  - a SET_BROADCAST that changes only the power (and/or texts, route) never restarts a BIG;
 *  - the build decides the preset (tx_rules.h): the P4's preset string is logged, never stored;
 *  - SET_CHAN_MAP, STATUS health / channel map and the shared EVENT codes of the link contract.
 */
#include "tx_app.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_bt.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "auracast_meta.h"
#include "bcast.h"
#include "board.h"
#include "link_proto.h"
#include "link_uart.h"
#include "tx_audio.h"
#include "tx_events.h"
#include "tx_rules.h"

static const char *TAG = "tx_app";

#define CFG_NVS_NAMESPACE "txapp"
#define CFG_NVS_KEY       "cfg"
#define CFG_MAGIC_V1      0x54584331u /* "TXC1": the layout up to slot[] (before 2026-10-24) */
#define CFG_MAGIC         0x54584332u /* "TXC2": + tdm_slot[] — bump when tx_config_t changes */
#define STATUS_PERIOD_MS  1000
#define SUMMARY_PERIOD_MS 10000
#define RETRY_PERIOD_MS   5000
#define LATE_EVENT_MS     10000 /* at most one "encoder late" event per this period */
#define LATE_GRACE_MS     3000  /* silence frames right after a start are the queue filling up */
#define STREAMING_SDUS    100   /* a slot sending this many SDUs (1 s) counts as on air */
#define RESETS_MAGIC      0x52535431u
#define QUIET_BOOT_MAX_MS 15000 /* after a crash: info logs back on air, or after this at the latest */

/* TDM builds honour SET_BROADCAST.i2s_channel: the TDM slot (0..3) that feeds the broadcast slot. */
#if defined(TX_AUDIO_HAS_TDM_INPUT) && CONFIG_AURACAST_TX_TDM_IN
#define ROUTES 1
#else
#define ROUTES 0
#endif

#if CONFIG_AURACAST_TX_HIGH_RELIABILITY
#define BUILD_HIGH_RELIABILITY true
#else
#define BUILD_HIGH_RELIABILITY false
#endif

typedef struct {
    uint32_t magic;
    uint8_t role;             /* link_board_role_t */
    uint8_t input;            /* tx_input_t */
    uint8_t high_reliability;
    int8_t tx_power_dbm;      /* as asked, conducted; 127 = CONFIG_AURACAST_TX_POWER_DBM */
    bcast_slot_cfg_t slot[BCAST_MAX_SLOTS];
    /* TXC2 (2026-10-24): fields from here on are missing in a TXC1 blob. */
    uint8_t tdm_slot[BCAST_MAX_SLOTS]; /* TDM slot feeding each broadcast slot (TDM builds) */
} tx_config_t;

#define CFG_V1_SIZE offsetof(tx_config_t, tdm_slot)

typedef enum { CMD_SET_BROADCAST, CMD_START, CMD_STOP, CMD_SET_INPUT, CMD_SET_MODE, CMD_SET_CHAN_MAP } cmd_type_t;

typedef struct {
    cmd_type_t type;
    union {
        struct {
            link_set_broadcast_t sb;
            bool sb_show_mode; /* the mode the link task judged it in (and acknowledged) */
        };
        struct {
            uint8_t map[LINK_CHAN_MAP_LEN];
            uint8_t action; /* tx_cm_action_t, as the link task acknowledged it */
        } cm;
        uint8_t mask;
        uint8_t input;
        uint8_t mode;
    };
} cmd_t;

/* Per broadcast slot, from the TDM input health (deci-dB: -1200 = digital silence); flags are the
 * contract's LINK_HEALTH_* (SILENT, DIGITAL_ZERO, CLIPPED, NOT_FED). */
typedef struct {
    int16_t rms_ddbfs;
    int16_t peak_ddbfs;
    uint8_t flags;
    uint8_t source;   /* TDM slot, LINK_HEALTH_SOURCE_NONE */
    uint32_t clips;   /* full-scale samples of that TDM slot since the input started */
} level_t;

static struct {
    tx_config_t cfg;
    uint8_t n_slots;          /* bcast_layout_max_slots(), at most BCAST_MAX_SLOTS */
    uint8_t addr[6];          /* MSB first */
    volatile bool show_mode;  /* set by the link task when SET_MODE is accepted */
    volatile bool link_came_up; /* set by the link task, handled by the app task */
    volatile bool link_air;     /* link task: the last START/STOP it queued was a START (true from boot:
                                 * the board starts on its own); SET_CHAN_MAP is judged against it */
    bool want_on_air;
    bool cfg_dirty;           /* RAM config differs from NVS; saved at the next STOP */
    QueueHandle_t cmd_q;
    link_uart_t link;
    int64_t idle_prev[2];
    int64_t cpu_t_prev;
    uint8_t cpu_pct[2];

    /* transmit power */
    int8_t tx_eff_dbm;        /* what was asked of the controller (the pick) */
    int8_t tx_used_dbm;       /* what it reports in use (read back once on air), STATUS.tx_power_dbm */
    bool tx_power_known;
    char preset_noted[LINK_PRESET_LEN]; /* the last P4 preset logged as not taken */

    /* channel map (SET_CHAN_MAP; RAM only) */
    volatile bool cm_pending;
    uint8_t cm_pending_map[LINK_CHAN_MAP_LEN];

    /* supervision */
    int64_t started_ms;       /* last broadcast start */
    bool streaming;           /* every slot on air and sending */
    bool error_reported;
    bool quiet_boot;          /* started after a crash: info logs off until on air (shorter gap) */
    uint32_t start_attempts;
    uint32_t underrun_prev[BCAST_MAX_SLOTS];
    uint32_t late_acc;
    uint8_t late_mask;
    int64_t next_late_event;
    bool in_live_locked;
    int64_t in_lost_ms;
    int64_t in_locked_ms;     /* last second the live input was seen locked */
    uint8_t slot_err[BCAST_MAX_SLOTS];
    bool have_levels;
    uint16_t level_window_ms;
    level_t level[BCAST_MAX_SLOTS];
    uint32_t clips_prev[TX_AUDIO_MAX_SLOTS];

    /* image (app rollback) */
    bool img_pending;

    /* events */
    SemaphoreHandle_t ev_mu;
    link_event_t ev_q[TX_EVENT_PENDING_MAX];
    uint8_t ev_head, ev_n;
    link_event_t boot_ev;
    link_event_t assert_ev; /* code 0: none; else the controller assert that caused the last reset */
} app;

/* Software resets since power-on (STATUS.resets), kept in RTC memory across resets. */
static RTC_NOINIT_ATTR uint32_t s_resets_magic;
static RTC_NOINIT_ATTR uint32_t s_resets;

/* The last failed Bluetooth controller check, kept across the reset it causes (tx_rules.h). The
 * controller of the pinned ESP-IDF calls these checks with the condition, also when it holds: the
 * wrappers are in IRAM (the controller runs them from interrupts, maybe with the cache off) and
 * return at once then; the controller of ESP-IDF master from 2026-11 calls them only when a check
 * fails (TX_BT_ASSERT_NO_COND).
 * CMakeLists.txt adds -Wl,--wrap for the four functions (ESP-IDF bt/porting_btdm/controller/
 * btdm_common/src/btdm_log.c, which prints the id and aborts). */
static RTC_NOINIT_ATTR tx_bt_assert_t s_bt_assert;

void __real_wr_btdm_assert(const char *file, int line, int p0, int p1);
void __wrap_wr_btdm_assert(const char *file, int line, int p0, int p1);
#ifdef TX_BT_ASSERT_NO_COND
/* ESP-IDF master from 2026-11 (CMakeLists.txt): called only for a failed check, never returns. */
void __real_wr_btdm_compressed_assert_x0(uint32_t id);
void __real_wr_btdm_compressed_assert_x1(uint32_t id, uint32_t p1);
void __real_wr_btdm_compressed_assert_x2(uint32_t id, uint32_t p1, uint32_t p2);
void __wrap_wr_btdm_compressed_assert_x0(uint32_t id);
void __wrap_wr_btdm_compressed_assert_x1(uint32_t id, uint32_t p1);
void __wrap_wr_btdm_compressed_assert_x2(uint32_t id, uint32_t p1, uint32_t p2);
#else
void __real_wr_btdm_compressed_assert_x0(uint32_t cond, uint32_t id);
void __real_wr_btdm_compressed_assert_x1(uint32_t cond, uint32_t id, uint32_t p1);
void __real_wr_btdm_compressed_assert_x2(uint32_t cond, uint32_t id, uint32_t p1, uint32_t p2);
void __wrap_wr_btdm_compressed_assert_x0(uint32_t cond, uint32_t id);
void __wrap_wr_btdm_compressed_assert_x1(uint32_t cond, uint32_t id, uint32_t p1);
void __wrap_wr_btdm_compressed_assert_x2(uint32_t cond, uint32_t id, uint32_t p1, uint32_t p2);
#endif

#ifdef CONFIG_BT_LE_CONTROLLER_LOG_DUMP_ONLY
/* esp_system panic.c, no public header (its port/panic_handler.c declares them the same way). */
extern void esp_panic_handler_disable_timg_wdts(void);
extern void esp_panic_handler_enable_rtc_wdt(uint32_t timeout_ms);
#define TX_BT_DUMP_RTC_WDT_MS 15000

/* Bench image btlog (docs/research/s31-app-btlog-master.md): a failed check first prints the
 * controller's debug status ("ID: 0x...." lines, over 30 KB), then its RAM log between
 * "[DUMP_START:" and ":DUMP_END]", all from the controller's interrupt on core 0. The interrupt
 * watchdog (300 ms) cut all five dumps of 11-04..06 inside the debug status, so the RAM log never
 * came out. Hand the watchdogs over as the panic handler does: the timer-group ones (interrupt and
 * task watchdog) off, the RTC watchdog on as the backstop of a dump that hangs. The panic handler
 * sets the RTC watchdog again once the real function aborts. Both functions run from flash, as does
 * esp_panic_handler_feed_wdts() that btdm_log.c's dump already calls: fine while nothing writes flash
 * (on air, rule 10). */
static void IRAM_ATTR bt_assert_dump_wdts(void)
{
    esp_panic_handler_disable_timg_wdts();
    esp_panic_handler_enable_rtc_wdt(TX_BT_DUMP_RTC_WDT_MS);
}
#else
static inline void bt_assert_dump_wdts(void) {}
#endif

#ifdef TX_BT_ASSERT_NO_COND
void IRAM_ATTR __wrap_wr_btdm_compressed_assert_x0(uint32_t id)
{
    tx_bt_assert_note(&s_bt_assert, TX_BT_ASSERT_ID, id, 0, 0, 0);
    bt_assert_dump_wdts();
    __real_wr_btdm_compressed_assert_x0(id);
}

void IRAM_ATTR __wrap_wr_btdm_compressed_assert_x1(uint32_t id, uint32_t p1)
{
    tx_bt_assert_note(&s_bt_assert, TX_BT_ASSERT_ID, id, 1, p1, 0);
    bt_assert_dump_wdts();
    __real_wr_btdm_compressed_assert_x1(id, p1);
}

void IRAM_ATTR __wrap_wr_btdm_compressed_assert_x2(uint32_t id, uint32_t p1, uint32_t p2)
{
    tx_bt_assert_note(&s_bt_assert, TX_BT_ASSERT_ID, id, 2, p1, p2);
    bt_assert_dump_wdts();
    __real_wr_btdm_compressed_assert_x2(id, p1, p2);
}
#else
void IRAM_ATTR __wrap_wr_btdm_compressed_assert_x0(uint32_t cond, uint32_t id)
{
    if (!cond) {
        tx_bt_assert_note(&s_bt_assert, TX_BT_ASSERT_ID, id, 0, 0, 0);
        bt_assert_dump_wdts();
        __real_wr_btdm_compressed_assert_x0(cond, id);
    }
}

void IRAM_ATTR __wrap_wr_btdm_compressed_assert_x1(uint32_t cond, uint32_t id, uint32_t p1)
{
    if (!cond) {
        tx_bt_assert_note(&s_bt_assert, TX_BT_ASSERT_ID, id, 1, p1, 0);
        bt_assert_dump_wdts();
        __real_wr_btdm_compressed_assert_x1(cond, id, p1);
    }
}

void IRAM_ATTR __wrap_wr_btdm_compressed_assert_x2(uint32_t cond, uint32_t id, uint32_t p1, uint32_t p2)
{
    if (!cond) {
        tx_bt_assert_note(&s_bt_assert, TX_BT_ASSERT_ID, id, 2, p1, p2);
        bt_assert_dump_wdts();
        __real_wr_btdm_compressed_assert_x2(cond, id, p1, p2);
    }
}
#endif

void IRAM_ATTR __wrap_wr_btdm_assert(const char *file, int line, int p0, int p1)
{
    tx_bt_assert_note(&s_bt_assert, TX_BT_ASSERT_LINE, (uint32_t)line, 2, (uint32_t)p0, (uint32_t)p1);
    bt_assert_dump_wdts();
    __real_wr_btdm_assert(file, line, p0, p1);
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* ------------------------------------------------------------------------- */
/* Events (tx_events.h)                                                       */
/* ------------------------------------------------------------------------- */

static void event_send(const link_event_t *e)
{
    uint8_t buf[LINK_EVENT_FULL_SIZE];
    int n = link_pack_event(e, buf, sizeof buf);
    if (n > 0) {
        link_uart_send(&app.link, LINK_MSG_EVENT, buf, (size_t)n);
    }
}

static void event_make(link_event_t *e, uint8_t level, uint16_t code, uint8_t slot_mask, int32_t value,
                       const char *fmt, va_list ap)
{
    memset(e, 0, sizeof *e);
    e->level = level;
    e->code = code;
    e->slot_mask = slot_mask;
    e->value = value;
    vsnprintf(e->text, sizeof e->text, fmt, ap);
    if (level >= LINK_EVT_ERROR) {
        ESP_LOGE(TAG, "EVENT 0x%04x %s", code, e->text);
    } else if (level == LINK_EVT_WARN) {
        ESP_LOGW(TAG, "EVENT 0x%04x %s", code, e->text);
    } else {
        ESP_LOGI(TAG, "EVENT 0x%04x %s", code, e->text);
    }
}

/* Any task. Sent now when the link is up, else kept (the newest TX_EVENT_PENDING_MAX) for link up.
 * slot_mask: the broadcast slots concerned (0 = the whole board); value: the code's number (the
 * contract's table for LINK_EVC_*, 0 for this firmware's own codes unless they say otherwise). */
static void tx_event_v(uint8_t level, uint16_t code, uint8_t slot_mask, int32_t value, const char *fmt, ...)
    __attribute__((format(printf, 5, 6)));
static void tx_event(uint8_t level, uint16_t code, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static void event_queue(const link_event_t *e)
{
    if (link_uart_is_up(&app.link)) {
        event_send(e); /* never under ev_mu: the link task holds the link's mutex when it gets here */
        return;
    }
    if (app.ev_mu == NULL) {
        return;
    }
    xSemaphoreTake(app.ev_mu, portMAX_DELAY);
    uint8_t slot = (uint8_t)((app.ev_head + app.ev_n) % TX_EVENT_PENDING_MAX);
    app.ev_q[slot] = *e;
    if (app.ev_n < TX_EVENT_PENDING_MAX) {
        app.ev_n++;
    } else {
        app.ev_head = (uint8_t)((app.ev_head + 1) % TX_EVENT_PENDING_MAX); /* oldest dropped */
    }
    xSemaphoreGive(app.ev_mu);
}

static void tx_event_v(uint8_t level, uint16_t code, uint8_t slot_mask, int32_t value, const char *fmt, ...)
{
    link_event_t e;
    va_list ap;
    va_start(ap, fmt);
    event_make(&e, level, code, slot_mask, value, fmt, ap);
    va_end(ap);
    event_queue(&e);
}

static void tx_event(uint8_t level, uint16_t code, const char *fmt, ...)
{
    link_event_t e;
    va_list ap;
    va_start(ap, fmt);
    event_make(&e, level, code, 0, 0, fmt, ap);
    va_end(ap);
    event_queue(&e);
}

/* App task, after the link came up: why and with which image the board started, then the backlog. */
static void events_flush(void)
{
    event_send(&app.boot_ev);
    if (app.assert_ev.code != 0) {
        event_send(&app.assert_ev);
    }
    for (;;) {
        link_event_t e;
        xSemaphoreTake(app.ev_mu, portMAX_DELAY);
        bool have = app.ev_n > 0;
        if (have) {
            e = app.ev_q[app.ev_head];
            app.ev_head = (uint8_t)((app.ev_head + 1) % TX_EVENT_PENDING_MAX);
            app.ev_n--;
        }
        xSemaphoreGive(app.ev_mu);
        if (!have) {
            return;
        }
        event_send(&e);
    }
}

static const char *reset_reason_name(esp_reset_reason_t r)
{
    switch (r) {
        case ESP_RST_POWERON:
            return "power-on";
        case ESP_RST_EXT:
            return "external pin";
        case ESP_RST_SW:
            return "software";
        case ESP_RST_PANIC:
            return "panic";
        case ESP_RST_INT_WDT:
            return "interrupt watchdog";
        case ESP_RST_TASK_WDT:
            return "task watchdog";
        case ESP_RST_WDT:
            return "watchdog";
        case ESP_RST_DEEPSLEEP:
            return "deep sleep";
        case ESP_RST_BROWNOUT:
            return "brownout";
        case ESP_RST_SDIO:
            return "SDIO";
        default:
            return "other";
    }
}

/* ------------------------------------------------------------------------- */
/* Configuration                                                              */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char *suffix;
    const char *lang;
    const char *program_info;
} version_default_t;

/* Study p.12: recommended metadata per version. */
static const version_default_t k_versions[4] = {
    {"INT", "eng", "International"},
    {"EL", "ell", "Ελληνικά"},
    {"AD", "ell", "Ακουστική περιγραφή"},
    {"KIDS", "ell", "Παιδική εκδοχή"},
};

/* Bounded copy; callers validate lengths first, truncation is only a last line of defence. */
static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strnlen(src, cap - 1) : 0;
    if (n) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

static uint8_t first_version_index(uint8_t role)
{
#if CONFIG_AURACAST_TX_LAYOUT_SUBGROUPS
    return 0; /* one board carries all versions */
#else
    return role == LINK_ROLE_B ? 2 : 0;
#endif
}

/* The default texts of slot i (the id stays: 0 is derived from the BT address at start). */
static void slot_default_texts(tx_config_t *c, uint8_t i)
{
    const version_default_t *v = &k_versions[(first_version_index(c->role) + i) % 4];
    bcast_slot_cfg_t *s = &c->slot[i];
    snprintf(s->name, sizeof s->name, "%.24s %s", CONFIG_AURACAST_VENUE_NAME, v->suffix);
    copy_str(s->lang, sizeof s->lang, v->lang);
    copy_str(s->program_info, sizeof s->program_info, v->program_info);
}

static void config_defaults(tx_config_t *c)
{
    memset(c, 0, sizeof *c);
    c->magic = CFG_MAGIC;
#if CONFIG_AURACAST_TX_ROLE_B
    c->role = LINK_ROLE_B;
#else
    c->role = LINK_ROLE_A;
#endif
#if CONFIG_AURACAST_TX_INPUT_I2S
    c->input = TX_INPUT_I2S;
#elif CONFIG_AURACAST_TX_INPUT_SYNTH
    c->input = TX_INPUT_TONE;
#else
    c->input = TX_INPUT_SILENCE;
#endif
#if CONFIG_AURACAST_TX_HIGH_RELIABILITY
    c->high_reliability = 1;
#endif
    c->tx_power_dbm = TX_POWER_DEFAULT_REQUEST;

    for (uint8_t i = 0; i < BCAST_MAX_SLOTS; i++) {
        if (i < app.n_slots) {
            slot_default_texts(c, i);
        }
        c->tdm_slot[i] = i; /* broadcast slot k from TDM slot k, as the P4 sends it */
    }
}

static bool tdm_slot_valid(uint8_t t)
{
#if ROUTES
    return t < TX_AUDIO_TDM_SLOTS || t == TX_AUDIO_SLOT_NOT_FED;
#else
    (void)t;
    return true; /* not honoured in I2S builds */
#endif
}

/* Slots a stored configuration did not carry (a TXC1 blob of a 2-slot build has empty slots 2-3)
 * or carries in a form bcast refuses get their defaults, so the start never fails on them. */
static void config_repair(tx_config_t *c)
{
    for (uint8_t i = 0; i < app.n_slots; i++) {
        bcast_slot_cfg_t *s = &c->slot[i];
        if (!am_broadcast_name_valid(s->name) || strnlen(s->name, sizeof s->name) > BCAST_NAME_MAX ||
            !am_language_valid(s->lang)) {
            ESP_LOGW(TAG, "slot %u: no stored names, using the defaults", i);
            slot_default_texts(c, i);
        }
        if (!tdm_slot_valid(c->tdm_slot[i])) {
            c->tdm_slot[i] = i;
        }
    }
}

static void config_load(tx_config_t *c)
{
    config_defaults(c);
    nvs_handle_t h;
    if (nvs_open(CFG_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        ESP_LOGI(TAG, "no stored configuration, using defaults");
        return;
    }
    tx_config_t stored;
    memset(&stored, 0, sizeof stored);
    size_t len = sizeof stored;
    esp_err_t err = nvs_get_blob(h, CFG_NVS_KEY, &stored, &len);
    if (err == ESP_OK && len == sizeof stored && stored.magic == CFG_MAGIC) {
        *c = stored;
        ESP_LOGI(TAG, "configuration loaded from NVS");
    } else if (err == ESP_OK && len == CFG_V1_SIZE && stored.magic == CFG_MAGIC_V1) {
        /* The firmware before 2026-10-24: same fields, no TDM slots (the defaults stay). */
        memcpy(c, &stored, CFG_V1_SIZE);
        c->magic = CFG_MAGIC;
        ESP_LOGI(TAG, "configuration loaded from NVS (TXC1; TDM slots default)");
    } else {
        ESP_LOGW(TAG, "stored configuration missing or from another firmware version, using defaults");
    }
    nvs_close(h);
    config_repair(c);
}

/* Only ever called while the broadcast is stopped. */
static void config_save(const tx_config_t *c)
{
    nvs_handle_t h;
    if (nvs_open(CFG_NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    if (nvs_set_blob(h, CFG_NVS_KEY, c, sizeof *c) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
}

/* Off air: write now. On air: no flash write (study p.32), saved at the next STOP. */
static void config_persist_or_defer(void)
{
    if (!bcast_on_air()) {
        config_save(&app.cfg);
        app.cfg_dirty = false;
    } else {
        app.cfg_dirty = true;
    }
}

static void config_fill_ids(tx_config_t *c)
{
    for (uint8_t i = 0; i < app.n_slots; i++) {
        if (c->slot[i].broadcast_id == 0) {
            c->slot[i].broadcast_id = am_broadcast_id_derive(app.addr, i);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Transmit power                                                             */
/* ------------------------------------------------------------------------- */

/* One level for advertising and the BIGs/BIS (research M13).
 *
 * The S31 controller (ESP-IDF 188e3e55, components/bt/porting_btdm/controller/ble/src/ble.c) keeps a
 * level per type and handle. Bench series 2 (2026-10-24) showed which calls work:
 *  - ESP_BLE_ENHANCED_PWR_TYPE_DEFAULT (handle ignored) works at any time. It is the level of every
 *    type and handle not set on its own, so advertising sets, BIG control and BIS created after it
 *    take it: set before every start.
 *  - The legacy esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV) maps to the enhanced ADV type with handle
 *    0xFF and failed every time (ESP_FAIL); its read-back (handle 0) gave level 8, not the set's. It is
 *    no longer used.
 *  - Per handle (ADV = the extended advertising handle, BIG_CTRL = the BIG handle, BIS = the BIS
 *    connection handle) the level can only be set once that set / BIG exists, and then applies at
 *    once. bcast's advertising set of broadcast b has handle b (bcast.c adv_start: instance = BIG
 *    index); the ISO handles are bcast's (BCAST_HAS_ISO_HANDLES).
 * bcast passes 127 ("no preference") in the extended advertising parameters. */
#define TX_PWR_BAD 0xFF

static int tx_power_level_now(void)
{
    return tx_power_pick(app.cfg.tx_power_dbm, CONFIG_AURACAST_TX_POWER_DBM, CONFIG_AURACAST_TX_POWER_MAX_DBM, NULL,
                         NULL);
}

static int pwr_read(esp_ble_enhanced_power_type_t type, uint16_t handle)
{
    int lv = (int)esp_ble_tx_power_get_enhanced(type, handle);
    return lv >= 0 && lv < TX_POWER_LEVELS ? lv : TX_PWR_BAD;
}

/* The level on everything that exists now (advertising sets; BIG control and BIS with their handles).
 * Returns the number of calls that failed. */
static int tx_power_set_handles(int level)
{
    int failed = 0;
    for (uint8_t b = 0; b < bcast_big_count(); b++) {
        failed += esp_ble_tx_power_set_enhanced(ESP_BLE_ENHANCED_PWR_TYPE_ADV, b, (esp_power_level_t)level) != ESP_OK;
    }
#ifdef BCAST_HAS_ISO_HANDLES
    for (uint8_t i = 0; i < app.n_slots; i++) {
        bcast_iso_handles_t h;
        if (bcast_get_iso_handles(i, &h) != ESP_OK) {
            continue; /* that BIS is not up yet: it takes the default level when it comes */
        }
        failed += esp_ble_tx_power_set_enhanced(ESP_BLE_ENHANCED_PWR_TYPE_BIG_CTRL, h.big_handle,
                                                (esp_power_level_t)level) != ESP_OK;
        failed += esp_ble_tx_power_set_enhanced(ESP_BLE_ENHANCED_PWR_TYPE_BIS, h.bis_handle,
                                                (esp_power_level_t)level) != ESP_OK;
    }
#endif
    return failed;
}

/* Before every start and on a live change: the default level, and the level on every set and BIS
 * that exists now (on air). EVENT TX_POWER when the setting changes or a call fails. */
static void apply_tx_power(void)
{
    int8_t eff = 0;
    bool cut = false;
    int level = tx_power_pick(app.cfg.tx_power_dbm, CONFIG_AURACAST_TX_POWER_DBM, CONFIG_AURACAST_TX_POWER_MAX_DBM,
                              &eff, &cut);
    esp_err_t e_def =
        esp_ble_tx_power_set_enhanced(ESP_BLE_ENHANCED_PWR_TYPE_DEFAULT, 0, (esp_power_level_t)level);
    int failed = bcast_on_air() ? tx_power_set_handles(level) : 0;
    int rb_def = pwr_read(ESP_BLE_ENHANCED_PWR_TYPE_DEFAULT, 0);
    if (app.tx_power_known && eff == app.tx_eff_dbm && e_def == ESP_OK && failed == 0) {
        return;
    }
    /* The prefix "TX power:" is for the bench (boot log). */
    ESP_LOGI(TAG, "TX power: %+d dBm conducted (level %d) for advertising + BIG/BIS; asked %d%s, ceiling %d dBm; "
                  "default set %s, read back %d; %s",
             eff, level, app.cfg.tx_power_dbm, app.cfg.tx_power_dbm == TX_POWER_DEFAULT_REQUEST ? " (default)" : "",
             CONFIG_AURACAST_TX_POWER_MAX_DBM, esp_err_to_name(e_def), rb_def,
             bcast_on_air() ? "on air: set per advertising set / BIS now" : "taken by the sets and BIGs of the next start");
    if (e_def != ESP_OK || failed) {
        tx_event_v(LINK_EVT_ERROR, TX_EVT_TX_POWER, 0, eff, "TX power %+d dBm not set (default %s, %d per-handle failed)",
                   eff, esp_err_to_name(e_def), failed);
    } else if (cut) {
        tx_event_v(LINK_EVT_WARN, TX_EVT_TX_POWER, 0, eff, "TX power %d dBm cut to %+d dBm (ceiling %d)",
                   app.cfg.tx_power_dbm, eff, CONFIG_AURACAST_TX_POWER_MAX_DBM);
    } else {
        tx_event_v(LINK_EVT_INFO, TX_EVT_TX_POWER, 0, eff, "TX power %+d dBm (adv + BIG/BIS)", eff);
    }
    app.tx_eff_dbm = eff;
    app.tx_used_dbm = eff; /* until tx_power_report() reads back what the controller uses */
    app.tx_power_known = true;
}

/* Once every slot is on air: set the level per handle again (the BIGs exist now) and read back what
 * the controller really uses. The prefix "TX power in use:" is for the bench. */
static void tx_power_report(void)
{
    int level = tx_power_level_now();
    int failed = tx_power_set_handles(level);
    char line[96];
    int n = snprintf(line, sizeof line, "default %d", pwr_read(ESP_BLE_ENHANCED_PWR_TYPE_DEFAULT, 0));
    bool differs = false;
    int adv0 = TX_PWR_BAD;
    for (uint8_t b = 0; b < bcast_big_count() && n > 0 && (size_t)n < sizeof line; b++) {
        int lv = pwr_read(ESP_BLE_ENHANCED_PWR_TYPE_ADV, b);
        adv0 = b == 0 ? lv : adv0;
        differs = differs || lv != level;
        n += snprintf(line + n, sizeof line - (size_t)n, ", adv set %u %d", b, lv);
    }
#ifdef BCAST_HAS_ISO_HANDLES
    for (uint8_t i = 0; i < app.n_slots && n > 0 && (size_t)n < sizeof line; i++) {
        bcast_iso_handles_t h;
        int lv = bcast_get_iso_handles(i, &h) == ESP_OK ? pwr_read(ESP_BLE_ENHANCED_PWR_TYPE_BIS, h.bis_handle)
                                                         : TX_PWR_BAD;
        differs = differs || lv != level;
        n += snprintf(line + n, sizeof line - (size_t)n, ", BIS %u %d", i, lv);
    }
#else
    if (n > 0 && (size_t)n < sizeof line) {
        snprintf(line + n, sizeof line - (size_t)n, ", BIS: the default (no handles from bcast)");
    }
#endif
    app.tx_used_dbm = adv0 != TX_PWR_BAD ? tx_power_level_dbm(adv0) : app.tx_eff_dbm;
    ESP_LOG_LEVEL(differs || failed ? ESP_LOG_ERROR : ESP_LOG_INFO, TAG,
                  "TX power in use: %+d dBm (level %d) asked; levels read back: %s%s", app.tx_eff_dbm, level, line,
                  failed ? " (per-handle set failed)" : "");
    if (differs || failed) {
        tx_event_v(LINK_EVT_ERROR, TX_EVT_TX_POWER, 0, app.tx_used_dbm, "TX power in use %+d dBm, asked %+d dBm",
                   app.tx_used_dbm, app.tx_eff_dbm);
    }
}

/* ------------------------------------------------------------------------- */
/* Broadcast control                                                          */
/* ------------------------------------------------------------------------- */

static void chan_map_take_pending(void);

static esp_err_t broadcast_apply_and_start(void)
{
    if (bcast_on_air()) {
        return ESP_OK; /* START while on air is a no-op */
    }
    config_fill_ids(&app.cfg);
    for (uint8_t i = 0; i < app.n_slots; i++) {
        esp_err_t err = bcast_set_slot(i, &app.cfg.slot[i]);
        if (err) {
            ESP_LOGE(TAG, "slot %u configuration rejected (%s)", i, esp_err_to_name(err));
            return err;
        }
    }
#if CONFIG_AURACAST_TX_LAYOUT_SUBGROUPS
    char group[BCAST_NAME_MAX + 1];
    snprintf(group, sizeof group, "%.32s", CONFIG_AURACAST_VENUE_NAME);
    if (bcast_set_group_name(group) != ESP_OK) {
        bcast_set_group_name("Auracast Cinema");
    }
#endif
    chan_map_take_pending();
    apply_tx_power();
    app.start_attempts++;
    app.started_ms = now_ms();
    app.streaming = false;
    app.error_reported = false;
    esp_err_t err = bcast_start();
    if (err == ESP_OK) {
        /* The advertising sets exist now: the level per set (the BIS follow in tx_power_report()). */
        tx_power_set_handles(tx_power_level_now());
        for (uint8_t i = 0; i < app.n_slots; i++) {
            ESP_LOGI(TAG, "slot %u: \"%s\" lang %s id 0x%06" PRIx32, i, app.cfg.slot[i].name, app.cfg.slot[i].lang,
                     app.cfg.slot[i].broadcast_id);
        }
    }
    return err;
}

static uint8_t all_slots_mask(void)
{
    return (uint8_t)((1u << app.n_slots) - 1u);
}

/* Stop, (persist,) restart: applies a slot's new broadcast_id or encryption in the advertising data
 * and the BIG(s). The whole board restarts (bcast_set_slot only while stopped); texts, power and the
 * route never come here unless a live relabel failed (reason RELABEL). */
static void broadcast_restart(bool persist, uint8_t slot, link_big_restart_reason_t why)
{
    bool was_on_air = app.want_on_air;
    bcast_stop();
    if (persist) {
        config_save(&app.cfg); /* off air: flash writes are allowed now */
        app.cfg_dirty = false;
    } else {
        app.cfg_dirty = true; /* show mode: persisted at the next STOP */
    }
    if (was_on_air) {
        tx_event_v(LINK_EVT_WARN, LINK_EVC_BIG_RESTART, all_slots_mask(), why, "slot %u changed (%s): all %u slots restarted",
                   slot, why == LINK_BIG_RESTART_RELABEL ? "live relabel failed" : "broadcast id / encryption",
                   app.n_slots);
        esp_err_t err = broadcast_apply_and_start();
        if (err != ESP_OK) {
            tx_event_v(LINK_EVT_ERROR, LINK_EVC_BIG_START_FAILED, all_slots_mask(), err,
                       "restart after reconfiguration failed (%s): retrying every %d s", esp_err_to_name(err),
                       RETRY_PERIOD_MS / 1000);
        }
    }
}

/* New texts of a slot on air without a restart, where the broadcast component can do it. */
static esp_err_t relabel_on_air(uint8_t slot)
{
#ifdef BCAST_HAS_UPDATE_LABELS
    esp_err_t err = bcast_update_slot_labels(slot, &app.cfg.slot[slot]);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "slot %u: names not updated on air (%s), restarting", slot, esp_err_to_name(err));
    }
    return err;
#else
    (void)slot;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

/* The TDM slot that feeds broadcast slot `slot`, from the next 10 ms tick (no restart). */
static void apply_route(uint8_t slot, uint8_t tdm)
{
    app.cfg.tdm_slot[slot] = tdm;
#if ROUTES
    esp_err_t err = tx_audio_set_slot_source(slot, tdm);
    if (tdm == TX_AUDIO_SLOT_NOT_FED) {
        tx_event(err ? LINK_EVT_WARN : LINK_EVT_INFO, TX_EVT_ROUTE, "slot %u: no TDM slot (silence)%s", slot,
                 err ? " - refused" : "");
    } else {
        tx_event(err ? LINK_EVT_WARN : LINK_EVT_INFO, TX_EVT_ROUTE, "slot %u takes TDM slot %u%s", slot, tdm,
                 err ? " - refused" : "");
    }
#endif
}

static tx_sb_held_t held_for(uint8_t slot)
{
    return (tx_sb_held_t){
        .slot = &app.cfg.slot[slot],
        .high_reliability = app.cfg.high_reliability,
        .tx_power_dbm = app.cfg.tx_power_dbm,
        .routes = ROUTES,
        .tdm_slot = app.cfg.tdm_slot[slot],
    };
}

/* The build decides the preset (tx_rules.h): a different one from the P4 is said once per value. */
static void note_preset(const link_set_broadcast_t *m)
{
    if (!tx_sb_preset_differs(bcast_preset_name(), m)) {
        return;
    }
    if (strncmp(app.preset_noted, m->preset, sizeof app.preset_noted) == 0) {
        return;
    }
    copy_str(app.preset_noted, sizeof app.preset_noted, m->preset);
    tx_event_v(LINK_EVT_WARN, TX_EVT_PRESET, (uint8_t)(1u << m->slot), 0,
               "preset %.7s from the P4 not taken: this build sends %s", app.preset_noted, bcast_preset_name());
}

static void handle_set_broadcast(const link_set_broadcast_t *m, bool show_mode)
{
    bcast_slot_cfg_t *s = &app.cfg.slot[m->slot];
    const tx_sb_held_t held = held_for(m->slot);
    /* Judged again in the mode the link task acknowledged it in: only an earlier queued change of
     * the same slot can make the answer differ. */
    tx_sb_action_t a = tx_sb_decide(&held, m, show_mode);
    bool route = a != TX_SB_LOCKED && tx_sb_route_differs(&held, m);
    bool power = a != TX_SB_LOCKED && tx_sb_power_differs(&held, m);

    note_preset(m);
    switch (a) {
        case TX_SB_SAME:
            /* The P4 re-sends the whole profile after every reconnect (e.g. a P4 reboot during a
             * show): identical settings must not interrupt the broadcast (study p.36). */
            return;
        case TX_SB_LOCKED:
            ESP_LOGW(TAG, "slot %u: change ignored, show mode (locked)", m->slot);
            return;
        case TX_SB_LATER:
        case TX_SB_ROUTE:
        case TX_SB_POWER:
            break;
        case TX_SB_RELABEL:
        case TX_SB_RECONFIGURE:
            *s = tx_sb_wanted(m, s);
            break;
    }
    if (route) {
        apply_route(m->slot, m->i2s_channel);
    }
    if (power) {
        /* Board-wide (every slot's SET_BROADCAST carries the profile's one value). Live: the default
         * level plus every advertising set and BIS that exists; no BIG restarts (bench series 2). */
        app.cfg.tx_power_dbm = m->tx_power_dbm;
        if (a != TX_SB_RECONFIGURE) {
            apply_tx_power();
            if (app.streaming) {
                tx_power_report();
            }
        }
    }
    if (a == TX_SB_ROUTE || a == TX_SB_POWER || a == TX_SB_LATER) {
        config_persist_or_defer();
        if (power) {
            ESP_LOGI(TAG, "slot %u: TX power %d set on air (no restart)", m->slot, m->tx_power_dbm);
        }
        return;
    }
    if (a == TX_SB_RELABEL && !bcast_on_air()) {
        /* Off air (stopped, or not started yet): the next start takes the new texts. */
        config_save(&app.cfg);
        app.cfg_dirty = false;
    } else if (a == TX_SB_RELABEL && relabel_on_air(m->slot) == ESP_OK) {
        app.cfg_dirty = true; /* on air: no flash write until the next STOP */
    } else {
        /* A new broadcast_id or encryption lives in the advertising data and the BIGs (or the live
         * relabel failed): restart the broadcast. In show mode the flash write waits for the next STOP. */
        broadcast_restart(!show_mode, m->slot, a == TX_SB_RELABEL ? LINK_BIG_RESTART_RELABEL : LINK_BIG_RESTART_SETTINGS);
    }
    /* "slot N reconfigured" is what tests/hw/test_link.py waits for. */
    ESP_LOGI(TAG, "slot %u reconfigured (%s): \"%s\" (%s) \"%s\"", m->slot, tx_sb_action_name(a), s->name, s->lang,
             s->program_info);
}

/* ------------------------------------------------------------------------- */
/* Channel map (SET_CHAN_MAP)                                                 */
/* ------------------------------------------------------------------------- */

/* Gives the map to bcast while the board is idle; bcast_start() sends it to the controller before
 * the advertising and the BIGs. */
static void chan_map_give(const uint8_t map[LINK_CHAN_MAP_LEN], const char *when)
{
    esp_err_t err = bcast_set_channel_map(map);
    unsigned used = link_chan_map_count(map);
    if (err == ESP_OK) {
        tx_event_v(LINK_EVT_INFO, LINK_EVC_CHAN_MAP_APPLIED, 0, (int32_t)used, "channel map: %u of 37 channels (%s)",
                   used, when);
    } else {
        tx_event_v(LINK_EVT_ERROR, LINK_EVC_CHAN_MAP_FAILED, 0, err, "channel map of %u channels refused (%s)", used,
                   esp_err_to_name(err));
    }
}

/* Called just before every start from idle: a NEXT_START map goes in now. */
static void chan_map_take_pending(void)
{
    if (!app.cm_pending || bcast_on_air()) {
        return;
    }
    app.cm_pending = false;
    chan_map_give(app.cm_pending_map, "pending map, at this start");
}

static void handle_set_chan_map(const uint8_t map[LINK_CHAN_MAP_LEN], tx_cm_action_t a)
{
    switch (a) {
        case TX_CM_BAD_ARGS:
        case TX_CM_BUSY:
            return; /* refused in the link task; nothing changes */
        case TX_CM_SAME:
        case TX_CM_DROP_PENDING:
            app.cm_pending = false;
            return;
        case TX_CM_PENDING:
            memcpy(app.cm_pending_map, map, LINK_CHAN_MAP_LEN);
            app.cm_pending = true;
            ESP_LOGI(TAG, "channel map of %u channels kept for the next start", link_chan_map_count(map));
            return;
        case TX_CM_APPLY_NOW:
            app.cm_pending = false;
            if (bcast_on_air()) {
                /* A START got in between (the ACK said OK): it waits for the next start instead. */
                memcpy(app.cm_pending_map, map, LINK_CHAN_MAP_LEN);
                app.cm_pending = true;
                ESP_LOGW(TAG, "channel map: the board went on air meanwhile, kept for the next start");
                return;
            }
            chan_map_give(map, "used from the next start");
            return;
    }
}

static void handle_cmd(const cmd_t *c)
{
    switch (c->type) {
        case CMD_SET_BROADCAST:
            handle_set_broadcast(&c->sb, c->sb_show_mode);
            break;
        case CMD_START: {
            app.want_on_air = true;
            esp_err_t err = broadcast_apply_and_start();
            if (err != ESP_OK) {
                tx_event_v(LINK_EVT_ERROR, LINK_EVC_BIG_START_FAILED, all_slots_mask(), err,
                           "start failed (%s): retrying every %d s", esp_err_to_name(err), RETRY_PERIOD_MS / 1000);
            }
            break;
        }
        case CMD_STOP:
            app.want_on_air = false;
            bcast_stop();
            app.streaming = false;
            if (app.cfg_dirty) {
                config_save(&app.cfg); /* off air now */
                app.cfg_dirty = false;
            }
            break;
        case CMD_SET_INPUT:
            app.cfg.input = c->input;
            tx_audio_set_input((tx_input_t)c->input);
            break;
        case CMD_SET_MODE: /* app.show_mode was set by the link task */
            ESP_LOGI(TAG, "%s mode", c->mode == LINK_MODE_SHOW ? "SHOW (locked but the names)" : "normal");
            break;
        case CMD_SET_CHAN_MAP:
            handle_set_chan_map(c->cm.map, (tx_cm_action_t)c->cm.action);
            break;
    }
}

/* ------------------------------------------------------------------------- */
/* Control link (runs in the link task: validate, queue, acknowledge)          */
/* ------------------------------------------------------------------------- */

static uint32_t parse_git_hash(const char *version)
{
    uint32_t h = 0;
    int n = 0;
    for (const char *p = version; *p && n < 8; p++, n++) {
        char ch = *p;
        uint32_t d = (ch >= '0' && ch <= '9') ? (uint32_t)(ch - '0')
                     : (ch >= 'a' && ch <= 'f') ? (uint32_t)(ch - 'a' + 10)
                                                : 0xff;
        if (d == 0xff) {
            return 0;
        }
        h = (h << 4) | d;
    }
    return h;
}

static void send_hello_ack(void)
{
    link_hello_ack_t m = {0};
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    const esp_app_desc_t *desc = esp_app_get_description();

    m.proto_ver = LINK_PROTO_VERSION;
    m.board_role = app.cfg.role;
    m.slot_count = app.n_slots;
    m.chip_rev_major = (uint8_t)(chip.revision / 100);
    m.chip_rev_minor = (uint8_t)(chip.revision % 100);
    memcpy(m.bd_addr, app.addr, sizeof m.bd_addr);
    copy_str(m.fw_version, sizeof m.fw_version, desc->version);
    m.git_hash = parse_git_hash(desc->version);

    uint8_t buf[LINK_HELLO_ACK_SIZE];
    int n = link_pack_hello_ack(&m, buf, sizeof buf);
    if (n > 0) {
        link_uart_send(&app.link, LINK_MSG_HELLO_ACK, buf, (size_t)n);
    }
}

static void update_cpu_load(void)
{
    int64_t now = esp_timer_get_time();
    int64_t dt = now - app.cpu_t_prev;
    if (dt <= 0) {
        return;
    }
    for (int core = 0; core < portNUM_PROCESSORS && core < 2; core++) {
        int64_t idle = (int64_t)ulTaskGetIdleRunTimeCounterForCore(core);
        int64_t d_idle = idle - app.idle_prev[core];
        app.idle_prev[core] = idle;
        int64_t busy = 100 - (d_idle * 100) / dt;
        app.cpu_pct[core] = (uint8_t)(busy < 0 ? 0 : busy > 100 ? 100 : busy);
    }
    app.cpu_t_prev = now;
}

static void send_status(void)
{
    link_status_t st = {0};
    tx_audio_stats_t as;
    tx_audio_get_stats(&as);

    uint8_t n = app.n_slots < LINK_MAX_SLOTS ? app.n_slots : (uint8_t)LINK_MAX_SLOTS;
    st.uptime_ms = (uint32_t)(esp_timer_get_time() / 1000);
    st.input_state = (uint8_t)as.input_state;
    st.slot_count = n;
    for (uint8_t i = 0; i < n; i++) {
        bcast_stats_t bs = {0};
        bcast_get_stats(i, &bs);
        st.slot[i].state = (uint8_t)bs.state; /* bcast_state_t matches link_slot_state_t */
        st.slot[i].error_code = app.slot_err[i];
        st.slot[i].sdu_sent = bs.sdu_sent;
        st.slot[i].sdu_late = bs.sdu_underrun;
    }
    st.ring_level_us = as.ring_level_us;
    st.drift_mppm = as.drift_mppm;
    st.slips = as.slips;
    st.inserts = as.inserts;
    st.cpu_enc_pct = app.cpu_pct[CONFIG_AURACAST_ENCODER_CORE];
    st.cpu_other_pct = app.cpu_pct[CONFIG_AURACAST_ENCODER_CORE ? 0 : 1];
    st.heap_internal_free = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    st.tx_power_dbm = app.tx_used_dbm;
    st.i2s_overruns = as.i2s_overruns;
    st.resets = (uint16_t)s_resets;

    /* Appended fields (contract link-wire-protocol 2026-10-24). The map is the one bcast hands the
     * controller at its starts: the one in use while on air. chan_map_hci stays 0 until bcast
     * reports the controller's answer. */
    bcast_get_channel_map(st.chan_map);
    st.chan_map_flags = app.cm_pending ? LINK_CHAN_MAP_PENDING : 0;
    st.chan_map_hci = 0;
    st.level_window_ms = app.level_window_ms;
    st.health_count = 0;
    if (app.have_levels) {
        /* Every slot the layout carries, also beyond slot[]'s 4 (a 2 x 3 layout reports 6). */
        st.health_count = app.n_slots < LINK_MAX_HEALTH ? app.n_slots : (uint8_t)LINK_MAX_HEALTH;
        for (uint8_t k = 0; k < st.health_count; k++) {
            const level_t *l = &app.level[k];
            st.health[k].source = l->source;
            st.health[k].input_state = (uint8_t)as.input_state;
            st.health[k].rms_dbfs_x10 = l->rms_ddbfs;
            st.health[k].peak_dbfs_x10 = l->peak_ddbfs;
            st.health[k].flags = l->flags;
            st.health[k].clips = l->clips;
        }
    }

    uint8_t buf[LINK_STATUS_FULL_SIZE(LINK_MAX_SLOTS, LINK_MAX_HEALTH)];
    int len = link_pack_status(&st, buf, sizeof buf);
    if (len > 0) {
        link_uart_send(&app.link, LINK_MSG_STATUS, buf, (size_t)len);
    }
}

static uint8_t queue_cmd(const cmd_t *c)
{
    return xQueueSend(app.cmd_q, c, 0) == pdTRUE ? LINK_ACK_OK : LINK_ACK_BUSY;
}

/* Validates a SET_BROADCAST in place; a 639-1 or 639-2/B language code becomes ISO 639-3. */
static bool set_broadcast_valid(link_set_broadcast_t *m)
{
    if (m->slot >= app.n_slots) {
        return false;
    }
    char lang[4];
    char was[LINK_LANG_LEN];
    copy_str(was, sizeof was, m->lang);
    bool mapped = tx_lang_normalize(m->lang, lang);
    if (mapped) {
        copy_str(m->lang, sizeof m->lang, lang);
    }
    /* i2s_channel with the TDM input: 0..3 = the TDM slot; 4 and above BAD_ARGS (link-protocol.md). */
    bool ok = am_broadcast_name_valid(m->name) && strlen(m->name) <= BCAST_NAME_MAX && am_language_valid(m->lang) &&
              strlen(m->program_info) <= BCAST_PROGRAM_INFO_MAX && (!ROUTES || m->i2s_channel < LINK_TDM_SLOTS);
    if (ok && mapped) {
        tx_event(LINK_EVT_INFO, TX_EVT_LANG_MAPPED, "slot %u: language \"%s\" taken as \"%s\"", m->slot, was, m->lang);
    }
    return ok;
}

static void on_link_frame(void *ctx, const link_header_t *hdr, const uint8_t *p, size_t len)
{
    uint8_t result = LINK_ACK_OK;
    cmd_t c;

    switch (hdr->type) {
        case LINK_MSG_HELLO:
            send_hello_ack();
            return;
        case LINK_MSG_GET_STATUS:
            send_status();
            return;
        case LINK_MSG_SET_BROADCAST:
            c.type = CMD_SET_BROADCAST;
            if (!link_unpack_set_broadcast(p, len, &c.sb) || !set_broadcast_valid(&c.sb)) {
                result = LINK_ACK_BAD_ARGS;
            } else {
                /* Normal mode: queue every valid request (the app task sorts it out). Show mode:
                 * locked, but an identical re-send (P4 reconnect) is OK and a change of only the
                 * texts or the TDM slot is taken (U16, tx_rules.h). */
                c.sb_show_mode = app.show_mode;
                if (!c.sb_show_mode) {
                    result = queue_cmd(&c);
                } else {
                    const tx_sb_held_t held = held_for(c.sb.slot);
                    tx_sb_action_t a = tx_sb_decide(&held, &c.sb, true);
                    result = (a == TX_SB_RELABEL || a == TX_SB_ROUTE) ? queue_cmd(&c) : tx_sb_ack(a);
                }
            }
            break;
        case LINK_MSG_START:
        case LINK_MSG_STOP: {
            link_slot_mask_t m;
            c.type = hdr->type == LINK_MSG_START ? CMD_START : CMD_STOP;
            /* Slots of a board start/stop together (one BIG per slot, but one audio clock). */
            result = link_unpack_slot_mask(p, len, &m) ? queue_cmd(&c) : LINK_ACK_BAD_ARGS;
            if (result == LINK_ACK_OK) {
                app.link_air = c.type == CMD_START;
            }
            break;
        }
        case LINK_MSG_SET_INPUT: {
            link_set_input_t m;
            c.type = CMD_SET_INPUT;
            if (!link_unpack_set_input(p, len, &m) || m.source > LINK_INPUT_SILENCE) {
                result = LINK_ACK_BAD_ARGS;
            } else if (app.show_mode) {
                result = LINK_ACK_LOCKED;
            } else {
                c.input = m.source;
                result = queue_cmd(&c);
            }
            break;
        }
        case LINK_MSG_SET_CHAN_MAP: {
            link_set_chan_map_t m;
            if (!link_unpack_set_chan_map(p, len, &m)) {
                result = LINK_ACK_BAD_ARGS;
                break;
            }
            /* Judged here (the ACK carries the answer) against the START/STOP order the P4 sent, so
             * an "apply now" right after a STOP is taken; the app task applies it after that STOP. */
            uint8_t in_use[LINK_CHAN_MAP_LEN];
            bcast_get_channel_map(in_use);
            tx_cm_action_t a = tx_chan_map_decide(m.chan_map, m.flags, in_use, app.link_air);
            result = tx_chan_map_ack(a);
            if (result == LINK_ACK_OK) {
                c.type = CMD_SET_CHAN_MAP;
                memcpy(c.cm.map, m.chan_map, sizeof c.cm.map);
                c.cm.action = (uint8_t)a;
                result = queue_cmd(&c);
            }
            break;
        }
        case LINK_MSG_SET_MODE: {
            link_set_mode_t m;
            c.type = CMD_SET_MODE;
            if (!link_unpack_set_mode(p, len, &m) || m.mode > LINK_MODE_SHOW) {
                result = LINK_ACK_BAD_ARGS;
            } else {
                c.mode = m.mode;
                result = queue_cmd(&c);
                if (result == LINK_ACK_OK) {
                    /* At once, so the next SET_BROADCAST is judged in the mode the P4 was told. */
                    app.show_mode = m.mode == LINK_MODE_SHOW;
                }
            }
            break;
        }
        default:
            result = LINK_ACK_UNSUPPORTED;
            break;
    }
    if (hdr->flags & LINK_FLAG_ACK_REQUESTED) {
        link_uart_send_ack(&app.link, hdr, result);
    }
}

static void on_link_event(void *ctx, uint32_t act)
{
    if (act & LINK_ACT_LINK_UP) {
        ESP_LOGI(TAG, "P4 link up");
        app.link_came_up = true; /* the app task sends the boot event and the backlog */
    }
    if (act & LINK_ACT_LINK_DOWN) {
        ESP_LOGW(TAG, "P4 link down — keeping current settings, broadcast continues");
    }
    if (act & LINK_ACT_VERSION_MISMATCH) {
        ESP_LOGE(TAG, "P4 speaks another link protocol version");
    }
}

/* ------------------------------------------------------------------------- */
/* Supervision                                                                */
/* ------------------------------------------------------------------------- */

static int16_t ddb(float dbfs)
{
    float v = dbfs * 10.0f;
    v = v < -1200.0f ? -1200.0f : v > 0.0f ? 0.0f : v;
    return (int16_t)(v - 0.5f);
}

/* Levels per broadcast slot from the TDM input health (TDM builds; nothing otherwise). */
static void update_levels(void)
{
#ifdef TX_AUDIO_HAS_TDM_INPUT
    tx_audio_tdm_stats_t ts;
    if (tx_audio_get_tdm_stats(&ts) != ESP_OK) {
        app.have_levels = false;
        return;
    }
    bool clipped[TX_AUDIO_TDM_SLOTS];
    for (int t = 0; t < TX_AUDIO_TDM_SLOTS; t++) {
        clipped[t] = ts.slot[t].clips != app.clips_prev[t];
        app.clips_prev[t] = ts.slot[t].clips;
    }
    for (uint8_t i = 0; i < app.n_slots; i++) {
        uint8_t src = i < TX_AUDIO_MAX_ENCODERS ? ts.slot_src[i] : TX_AUDIO_SLOT_NOT_FED;
        level_t *l = &app.level[i];
        if (src >= TX_AUDIO_TDM_SLOTS) {
            *l = (level_t){.rms_ddbfs = LINK_DBFS_X10_FLOOR, .peak_ddbfs = LINK_DBFS_X10_FLOOR,
                           .flags = LINK_HEALTH_NOT_FED, .source = LINK_HEALTH_SOURCE_NONE};
            continue;
        }
        const tx_audio_slot_health_t *h = &ts.slot[src];
        l->rms_ddbfs = ddb(h->rms_dbfs);
        l->peak_ddbfs = ddb(h->peak_dbfs);
        l->flags = (uint8_t)((ts.window_ms && h->quiet_ms >= ts.window_ms ? LINK_HEALTH_SILENT : 0) |
                             (ts.window_ms && h->zero_ms >= ts.window_ms ? LINK_HEALTH_DIGITAL_ZERO : 0) |
                             (clipped[src] ? LINK_HEALTH_CLIPPED : 0));
        l->source = src;
        l->clips = h->clips;
    }
    app.level_window_ms = (uint16_t)(ts.window_ms > 0xffffu ? 0xffffu : ts.window_ms);
    app.have_levels = true;
#endif
}

/* Once per second: input, encoder, broadcast state, levels; EVENT on every change. */
static void supervise(int64_t now)
{
    /* Input: only the live input (the P4's clock) can be lost. */
    tx_audio_stats_t as;
    tx_audio_get_stats(&as);
    if (tx_audio_get_input() == TX_INPUT_I2S) {
        /* One input feeds every slot: slot_mask 0 (the whole board). */
        bool locked = as.input_state == TX_IN_LOCKED;
        if (locked && !app.in_live_locked) {
            if (app.in_lost_ms) {
                int64_t away = now - app.in_lost_ms;
                tx_event_v(LINK_EVT_INFO, LINK_EVC_INPUT_BACK, 0, (int32_t)away, "input back after %" PRId64 " ms", away);
            } else {
                tx_event_v(LINK_EVT_INFO, LINK_EVC_INPUT_BACK, 0, 0, "input locked");
            }
            app.in_lost_ms = 0;
        } else if (!locked && app.in_live_locked) {
            app.in_lost_ms = now;
            tx_event_v(LINK_EVT_WARN, LINK_EVC_INPUT_LOST, 0, (int32_t)(now - app.in_locked_ms),
                       "input lost (no P4 clock): broadcasts carry silence");
        }
        if (locked) {
            app.in_locked_ms = now;
        }
        app.in_live_locked = locked;
    } else {
        app.in_live_locked = false;
        app.in_lost_ms = 0;
    }

    update_levels();

    /* Broadcast slots. */
    bool all_streaming = bcast_on_air();
    bool any_error = false;
    for (uint8_t i = 0; i < app.n_slots; i++) {
        bcast_stats_t bs = {0};
        bcast_get_stats(i, &bs);
        /* bcast's counters start again at 0 after a restart. */
        uint32_t late = bs.sdu_underrun >= app.underrun_prev[i] ? bs.sdu_underrun - app.underrun_prev[i] : bs.sdu_underrun;
        app.underrun_prev[i] = bs.sdu_underrun;
        bool counted = bs.state == BCAST_STATE_ON_AIR && now - app.started_ms >= LATE_GRACE_MS;
        if (counted && late) {
            app.late_acc += late;
            app.late_mask |= (uint8_t)(1u << i);
        }
        all_streaming = all_streaming && bs.state == BCAST_STATE_ON_AIR && bs.sdu_sent >= STREAMING_SDUS;
        any_error = any_error || bs.state == BCAST_STATE_ERROR;
        app.slot_err[i] = bs.state == BCAST_STATE_ERROR                          ? TX_SLOT_ERR_START
                          : (counted && late)                                    ? TX_SLOT_ERR_ENCODER_LATE
                          : (app.have_levels && (app.level[i].flags & LINK_HEALTH_NOT_FED)) ? TX_SLOT_ERR_NOT_FED
                                                                                 : TX_SLOT_ERR_NONE;
    }
    if (app.late_acc && now >= app.next_late_event) {
        /* At most one per LATE_EVENT_MS for all slots together (the contract: per slot). */
        tx_event_v(LINK_EVT_WARN, LINK_EVC_ENCODER_LATE, app.late_mask, (int32_t)app.late_acc,
                   "encoder late: %" PRIu32 " silence frames (slots 0x%02x)", app.late_acc, app.late_mask);
        app.late_acc = 0;
        app.late_mask = 0;
        app.next_late_event = now + LATE_EVENT_MS;
    }
    if (app.quiet_boot && (all_streaming || now >= QUIET_BOOT_MAX_MS)) {
        esp_log_level_set("*", (esp_log_level_t)CONFIG_LOG_DEFAULT_LEVEL);
        app.quiet_boot = false;
        ESP_LOGI(TAG, "info logs on again (%s)", all_streaming ? "on air" : "not on air yet");
    }
    if (all_streaming && !app.streaming) {
        tx_power_report(); /* every BIG exists now: the power really in use */
        tx_event_v(LINK_EVT_INFO, TX_EVT_ON_AIR, all_slots_mask(), (int32_t)app.start_attempts,
                   "on air: %u slots, %s, %+d dBm (start %" PRIu32 ")", app.n_slots, bcast_preset_name(),
                   app.tx_used_dbm, app.start_attempts);
    }
    app.streaming = all_streaming;
    if (app.want_on_air && any_error && !app.error_reported) {
        uint8_t mask = 0;
        for (uint8_t i = 0; i < app.n_slots; i++) {
            mask |= app.slot_err[i] == TX_SLOT_ERR_START ? (uint8_t)(1u << i) : 0;
        }
        tx_event_v(LINK_EVT_ERROR, LINK_EVC_BIG_START_FAILED, mask, ESP_FAIL, "broadcast in error: retrying every %d s",
                   RETRY_PERIOD_MS / 1000);
        app.error_reported = true;
    }
}

/* App rollback (study p.39, research M11): confirm a new image once every slot is on air and
 * sending, whichever start attempt got there; roll back one that does not get there in time. */
static void image_at_boot(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    app.img_pending = run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY;
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t d;
    if (bad && esp_ota_get_partition_description(bad, &d) == ESP_OK) {
        tx_event_v(LINK_EVT_ERROR, LINK_EVC_IMAGE_ROLLED_BACK, 0, (int32_t)parse_git_hash(d.version),
                   "image %.24s in %s is invalid (rolled back)", d.version, bad->label);
    }
    if (app.img_pending) {
        tx_event(LINK_EVT_INFO, TX_EVT_IMAGE_PENDING, "new image: confirmed once on air (rollback after %d s)",
                 CONFIG_AURACAST_TX_CONFIRM_TIMEOUT_S);
    }
}

static void image_supervise(int64_t now)
{
    if (!app.img_pending) {
        return;
    }
    if (app.streaming) {
        esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
        app.img_pending = false;
        /* The prefix "image confirmed" is for the bench (boot log). */
        if (err == ESP_OK) {
            tx_event_v(LINK_EVT_INFO, LINK_EVC_IMAGE_CONFIRMED, 0, (int32_t)parse_git_hash(esp_app_get_description()->version),
                       "image confirmed: on air, start %" PRIu32, app.start_attempts);
        } else {
            tx_event(LINK_EVT_ERROR, TX_EVT_IMAGE_PENDING, "image not confirmed: on air, start %" PRIu32 " (%s)",
                     app.start_attempts, esp_err_to_name(err));
        }
        return;
    }
#if CONFIG_AURACAST_TX_CONFIRM_TIMEOUT_S > 0
    if (now >= (int64_t)CONFIG_AURACAST_TX_CONFIRM_TIMEOUT_S * 1000 && esp_ota_check_rollback_is_possible()) {
        tx_event(LINK_EVT_ERROR, TX_EVT_IMAGE_ROLLBACK_NOW, "new image not on air in %d s: rolling back",
                 CONFIG_AURACAST_TX_CONFIRM_TIMEOUT_S);
        vTaskDelay(pdMS_TO_TICKS(200)); /* the event reaches the P4 */
        bcast_stop();
        esp_ota_mark_app_invalid_rollback_and_reboot(); /* returns only on failure */
        app.img_pending = false;
    }
#else
    (void)now;
#endif
}

/* ------------------------------------------------------------------------- */
/* Main loop                                                                  */
/* ------------------------------------------------------------------------- */

static void log_summary(void)
{
    tx_audio_stats_t as;
    tx_audio_get_stats(&as);
    /* The formats of the next two lines are parsed by tests/hw (conftest.py): only append. */
    ESP_LOGI(TAG, "in=%d ring=%" PRIu32 "us drift=%" PRId32 "mppm slip/ins/reset=%" PRIu32 "/%" PRIu32 "/%" PRIu32
                  " enc=%" PRIu32 "us(max %" PRIu32 ") cpu=%u/%u%% link=%s",
             (int)as.input_state, as.ring_level_us, as.drift_mppm, as.slips, as.inserts, as.resets, as.enc_us_avg,
             as.enc_us_max, app.cpu_pct[0], app.cpu_pct[1], link_uart_is_up(&app.link) ? "up" : "down");
    for (uint8_t i = 0; i < app.n_slots; i++) {
        bcast_stats_t bs = {0};
        bcast_get_stats(i, &bs);
        ESP_LOGI(TAG, "  slot %u state=%d sent=%" PRIu32 " underrun=%" PRIu32 " err=%" PRIu32 " drift=%" PRIu32
                      " not_sent=%" PRIu32,
                 i, (int)bs.state, bs.sdu_sent, bs.sdu_underrun, bs.send_err, bs.drift_events, bs.tx_not_sent);
    }
    if (app.have_levels) {
        char line[160];
        int n = 0;
        for (uint8_t i = 0; i < app.n_slots && n >= 0 && (size_t)n < sizeof line; i++) {
            const level_t *l = &app.level[i];
            int r = l->rms_ddbfs < 0 ? -l->rms_ddbfs : l->rms_ddbfs; /* levels are <= 0 dBFS */
            int p = l->peak_ddbfs < 0 ? -l->peak_ddbfs : l->peak_ddbfs;
            n += snprintf(line + n, sizeof line - (size_t)n, " s%u -%d.%d/-%d.%d%s%s%s%s", i, r / 10, r % 10, p / 10,
                          p % 10, l->flags & LINK_HEALTH_SILENT ? " quiet" : "",
                          l->flags & LINK_HEALTH_DIGITAL_ZERO ? " zero" : "", l->flags & LINK_HEALTH_CLIPPED ? " CLIP" : "",
                          l->flags & LINK_HEALTH_NOT_FED ? " not-fed" : "");
        }
        ESP_LOGI(TAG, "  levels rms/peak dBFS:%s", line);
    }
    ESP_LOGI(TAG, "  heap internal free %u (min %u), resets %" PRIu32 ", tx %+d dBm, image %s",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL), s_resets, app.tx_eff_dbm,
             app.img_pending ? "PENDING" : "valid");
}

void tx_app_run(void)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    ESP_LOGI(TAG, "fw-s31-tx %s (ESP-IDF %s)", desc->version, desc->idf_ver);
#ifdef CONFIG_BT_LE_CONTROLLER_LOG_DUMP_ONLY
    /* Bench image (variant btlog, docs/research/s31-app-btlog.md): the controller keeps its log in
     * RAM and prints it at an assert, before the id, between "[DUMP_START:" and ":DUMP_END]". A
     * warning, so it also prints after a crash (quiet start). */
    ESP_LOGW(TAG, "controller log on: dump only, level %d, buffers %d+%d+%d bytes, printed at a controller assert "
             "(watchdogs: RTC %d ms for the dump)",
             CONFIG_BT_LE_CONTROLLER_LOG_OUTPUT_LEVEL, CONFIG_BT_LE_LOG_CTRL_BUF1_SIZE, CONFIG_BT_LE_LOG_CTRL_BUF2_SIZE,
             CONFIG_BT_LE_LOG_HCI_BUF_SIZE, TX_BT_DUMP_RTC_WDT_MS);
#endif

    app.ev_mu = xSemaphoreCreateMutex();
    app.cmd_q = xQueueCreate(4, sizeof(cmd_t));

    esp_reset_reason_t why = esp_reset_reason();
    if (s_resets_magic != RESETS_MAGIC || why == ESP_RST_POWERON) {
        s_resets_magic = RESETS_MAGIC;
        s_resets = 0;
    } else {
        s_resets++;
    }
    /* The boot event is not queued: it is sent at every link up (events_flush). */
    char boot_text[128];
    snprintf(boot_text, sizeof boot_text, "boot: %s reset (%" PRIu32 " since power-on), fw %.24s", reset_reason_name(why),
             s_resets, desc->version);
    copy_str(app.boot_ev.text, sizeof app.boot_ev.text, boot_text); /* the event text holds 63 */
    app.boot_ev.level = (why == ESP_RST_POWERON || why == ESP_RST_SW || why == ESP_RST_EXT) ? LINK_EVT_INFO : LINK_EVT_WARN;
    app.boot_ev.code = TX_EVT_BOOT;
    ESP_LOGI(TAG, "EVENT 0x%04x %s", TX_EVT_BOOT, app.boot_ev.text);
    tx_bt_assert_t bta;
    if (tx_bt_assert_boot(&s_bt_assert, why == ESP_RST_POWERON, &bta)) {
        /* Sent with the boot event at every link up, like it. */
        char t[LINK_EVENT_TEXT_LEN];
        tx_bt_assert_text(&bta, t, sizeof t);
        copy_str(app.assert_ev.text, sizeof app.assert_ev.text, t);
        app.assert_ev.level = LINK_EVT_ERROR;
        app.assert_ev.code = TX_EVT_BT_ASSERT;
        app.assert_ev.value = (int32_t)bta.id;
        ESP_LOGE(TAG, "EVENT 0x%04x %s", TX_EVT_BT_ASSERT, app.assert_ev.text);
    }
    /* After a crash every 100 ms counts (the audience hears the gap): the info lines of the start
     * cost about 0.35 s at 115200 baud before the BIGs exist. Warnings and errors still print; the
     * info logs come back once every slot is on air (supervise). */
    if (why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT || why == ESP_RST_WDT) {
        ESP_LOGW(TAG, "started after a crash: info logs off until on air");
        esp_log_level_set("*", ESP_LOG_WARN);
        app.quiet_boot = true;
    }

    uint8_t layout = bcast_layout_max_slots();
    app.n_slots = layout < 1 ? 1 : layout > BCAST_MAX_SLOTS ? BCAST_MAX_SLOTS : layout;
    if (app.n_slots > TX_AUDIO_MAX_SLOTS) {
        app.n_slots = TX_AUDIO_MAX_SLOTS;
    }
    if (app.n_slots != layout) {
        ESP_LOGW(TAG, "layout has %u slots, this firmware names %u", layout, app.n_slots);
    }
    config_load(&app.cfg);
    image_at_boot();

    /* The build decides the preset (tx_rules.h): a high_reliability stored by older firmware from the
     * P4's preset (bench series 2: 48_2_2 came back as 48_2_1) is not used. */
    bool build_hr = BUILD_HIGH_RELIABILITY;
    if ((bool)app.cfg.high_reliability != build_hr) {
        ESP_LOGW(TAG, "stored preset choice (high reliability %u, from an older firmware) ignored: the build decides",
                 app.cfg.high_reliability);
        app.cfg.high_reliability = build_hr;
    }
    const bcast_init_cfg_t bc = {
        .slot_count = app.n_slots,
        .high_reliability = build_hr,
        .adv_tx_power_dbm = TX_POWER_DEFAULT_REQUEST, /* no preference: the level set in apply_tx_power() */
        .tick_cb = tx_audio_on_tick,
        .tick_arg = NULL,
        .preset = NULL, /* the build's: Kconfig AURACAST_TX_PRESET, else 24_2_1 / 24_2_2 with high reliability */
    };
    ESP_ERROR_CHECK(bcast_init(&bc));
    /* The prefix "preset " is for the bench (boot log). */
    ESP_LOGI(TAG, "preset %s, decided by the build (the P4's SET_BROADCAST preset is not taken)", bcast_preset_name());
    bcast_get_address(app.addr);
    ESP_LOGI(TAG, "role %c, BT address %02X:%02X:%02X:%02X:%02X:%02X, %u slots", app.cfg.role == LINK_ROLE_B ? 'B' : 'A',
             app.addr[0], app.addr[1], app.addr[2], app.addr[3], app.addr[4], app.addr[5], app.n_slots);

    tx_audio_cfg_t ac = {
        .slot_count = app.n_slots,
        .input = (tx_input_t)app.cfg.input,
        .sdu_octets = bcast_sdu_octets(),
        .out_rate_hz = bcast_sample_rate_hz(),
        .frame_us = bcast_frame_duration_us(),
        .i2s_bclk_gpio = BOARD_I2S_BCLK,
        .i2s_ws_gpio = BOARD_I2S_WS,
        .i2s_din_gpio = BOARD_I2S_DIN,
        .encoder_core = CONFIG_AURACAST_ENCODER_CORE,
    };
    uint8_t v0 = first_version_index(app.cfg.role);
    for (uint8_t i = 0; i < app.n_slots; i++) {
        ac.slot_channel[i] = i % 2;                       /* L = first version, R = second (study p.19) */
        ac.slot_ident[i] = (uint8_t)((v0 + i) % 4 + 1);   /* INT=1, EL=2, AD=3, KIDS=4 beeps */
    }
#if ROUTES
    /* The TDM slot of every broadcast slot as stored (the P4's last SET_BROADCAST.i2s_channel). */
    ac.slot_map_set = 1;
    for (uint8_t k = 0; k < TX_AUDIO_MAX_ENCODERS; k++) {
        ac.slot_tdm[k] = k < app.n_slots ? app.cfg.tdm_slot[k] : TX_AUDIO_SLOT_NOT_FED;
    }
#endif
    ESP_ERROR_CHECK(tx_audio_init(&ac));

    uint8_t silence[BCAST_MAX_SDU];
    ESP_ERROR_CHECK(tx_audio_encode_silence(silence, bcast_sdu_octets()));
    bcast_set_silence_frame(silence, bcast_sdu_octets());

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
    app.link_air = true; /* the board starts on its own (below) */
    ESP_ERROR_CHECK(link_uart_start(&app.link, &lc));

    /* The broadcast starts on its own: a board that reboots during a screening must come back on
     * air with its last settings without waiting for the P4. The image is confirmed in the loop,
     * once every slot is on air (image_supervise). */
    app.want_on_air = true;
    esp_err_t start_err = broadcast_apply_and_start();
    if (start_err != ESP_OK) {
        tx_event_v(LINK_EVT_ERROR, LINK_EVC_BIG_START_FAILED, all_slots_mask(), start_err,
                   "initial start failed (%s): retrying every %d s", esp_err_to_name(start_err), RETRY_PERIOD_MS / 1000);
    }
    ESP_LOGI(TAG, "heap after start: internal free %u, largest block %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    esp_task_wdt_add(NULL);
    int64_t next_status = 0, next_summary = 0, next_retry = now_ms() + RETRY_PERIOD_MS;
    app.cpu_t_prev = esp_timer_get_time();
    for (;;) {
        cmd_t c;
        if (xQueueReceive(app.cmd_q, &c, pdMS_TO_TICKS(100)) == pdTRUE) {
            handle_cmd(&c);
        }
        esp_task_wdt_reset();

        int64_t now = now_ms();
        if (app.link_came_up) {
            app.link_came_up = false;
            events_flush();
        }
        if (now >= next_status) {
            next_status = now + STATUS_PERIOD_MS;
            update_cpu_load();
            supervise(now);
            send_status();
            image_supervise(now);
        }
        if (now >= next_summary) {
            next_summary = now + SUMMARY_PERIOD_MS;
            log_summary();
        }
        /* Self-healing: if we should be on air but are not (a start failed) or any slot ended in
         * ERROR, stop and start again every 5 s, with the same settings. */
        if (app.want_on_air && now >= next_retry) {
            bool any_error = false;
            for (uint8_t i = 0; i < app.n_slots; i++) {
                bcast_stats_t bs = {0};
                bcast_get_stats(i, &bs);
                any_error = any_error || bs.state == BCAST_STATE_ERROR;
            }
            if (!bcast_on_air() || any_error) {
                next_retry = now + RETRY_PERIOD_MS;
                tx_event_v(LINK_EVT_WARN, LINK_EVC_BIG_RESTART, all_slots_mask(), LINK_BIG_RESTART_CONTROLLER,
                           "self-healing: restart attempt %" PRIu32 " (%s)", app.start_attempts + 1,
                           any_error ? "a slot in error" : "not on air");
                bcast_stop();
                broadcast_apply_and_start();
            }
        }
    }
}
