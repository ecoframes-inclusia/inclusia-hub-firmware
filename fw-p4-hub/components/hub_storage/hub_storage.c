/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_storage — microSD on the Waveshare ESP32-P4-Module-DEV-KIT (docs/hardware/waveshare-p4.md):
 * SDMMC slot 0 (IO-MUX pins 39-44, 4-bit), IO rail from the on-chip LDO channel 4, card VDD switched
 * by a P-MOSFET whose gate is GPIO45 (low = card powered). No card-detect pin.
 * The card layout, the profile library, control.ini and the journal: docs/storage.md. The pure file
 * logic is in storage_files.c (host-tested).
 */
#include "hub_storage.h"

#include <errno.h>
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sdkconfig.h"
#include "sdmmc_cmd.h"
#include "storage_files.h"

static const char *TAG = "hub_storage";

#define MOUNT          CONFIG_HUB_STORAGE_MOUNT_POINT
#define LIB_DIR        MOUNT "/profiles"
#define LIVE_NAME      "profile.ini"
#define LINE_MAX_LEN   256
#define PROFILE_MAX    HUB_STORAGE_PROFILE_MAX_BYTES
#define FLUSH_EVERY    10
#define LOCK_WAIT_MS   2000
#define WRITER_STACK   6144

#if CONFIG_FATFS_LFN_NONE
/* Without long file names FATFS only accepts 8.3 names. */
#define EXAMPLE_NAME "profexam.ini"
#else
#define EXAMPLE_NAME "profile.example.ini"
#endif

/* Only the fallback: hub_app sets its own header with hub_storage_set_log_header(). This is hub_app's
 * header of 2026-09-29 (one block per S31), so a build that forgets to set it still names the columns. */
/* The most direct copies this build allows ([direct] max_copies, docs/storage.md): net_mcast's cap. */
#ifdef CONFIG_HUB_MCAST_DIRECT_MAX_COPIES
#define DIRECT_COPIES_CAP CONFIG_HUB_MCAST_DIRECT_MAX_COPIES
#else
#define DIRECT_COPIES_CAP HUB_STORAGE_DIRECT_COPIES_MAX
#endif

#define DEFAULT_HEADER                                                                                          \
    "uptime_s,usb_state,usb_fifo_us,usb_fb_millihz,usb_underruns,clk_ppm,clk_wire_ppm,clk_warn,"                \
    "s31,ring_us,drift_mppm,late_slot0,late_slot1,s31,ring_us,drift_mppm,late_slot0,late_slot1"

static struct {
    sdmmc_card_t *card;
    sd_pwr_ctrl_handle_t pwr;
    atomic_bool mounted;
    uint32_t boot_counter;
    char log_path[64];
    char journal_path[64];
    const char *header;
    QueueHandle_t q;  /* metrics CSV lines */
    QueueHandle_t jq; /* journal lines */
    TaskHandle_t writer;
    atomic_bool writer_ready;
    SemaphoreHandle_t profile_lock; /* the card's profile files and the buffers below */
    atomic_uint written;
    atomic_uint dropped;
    atomic_bool log_failed;
    atomic_uint j_written;
    atomic_uint j_dropped;
    atomic_bool j_failed;
    hub_storage_pin_t pin_state; /* set once in hub_storage_start() */
    char pin[HUB_STORAGE_PIN_MAX + 1];
    hub_storage_venue_t venue; /* set once in hub_storage_start(), then venue_read */
    hub_storage_direct_t direct; /* likewise */
    atomic_bool venue_read;
    atomic_bool ro_reported; /* the one "cannot be written" line is in the log */
} s = {.header = DEFAULT_HEADER};

/*
 * The card's text buffer (profiles, control.ini) and the parse scratch are in PSRAM (EXT_RAM_BSS_ATTR,
 * CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY in sdkconfig.defaults): 12.4 KB with write_example_profile()'s p off
 * the internal DMA-capable RAM (2026-11-07). Only the CPU and the SD driver touch them, from tasks, under
 * profile_lock. s_profile_text sits on a cache line: fread()/fwrite() of 128 B or more go straight to FatFs, which
 * moves whole sectors from and to it by DMA; an unaligned buffer would go through a bounce buffer from the
 * DMA-capable heap, up to 16 sectors (8 KB) per call (sdmmc_read_sectors()/sdmmc_write_sectors()). 128 = the P4's
 * largest cache line (64 in the show line); a sector is 512 B, so the length fits too. docs/storage.md "RAM".
 */
#define CARD_ALIGN 128
static EXT_RAM_BSS_ATTR __attribute__((aligned(CARD_ALIGN))) char s_profile_text[PROFILE_MAX + 1];
static EXT_RAM_BSS_ATTR show_profile_t s_scratch; /* hub_storage_profile_save() parses into it */

/* ------------------------------------------------------------------------- */
/* Mount                                                                      */
/* ------------------------------------------------------------------------- */

/* The SD driver logs errors when no card answers; a missing card is normal for us. */
static const char *const k_sd_tags[] = {"vfs_fat_sdmmc", "sdmmc_common", "sdmmc_cmd", "sdmmc_init",
                                        "sdmmc_sd",      "sdmmc_req",    "sdmmc_periph", "vfs_fat"};

static void quiet_sd_logs(bool quiet)
{
    for (size_t i = 0; i < sizeof k_sd_tags / sizeof k_sd_tags[0]; i++) {
        esp_log_level_set(k_sd_tags[i], quiet ? ESP_LOG_NONE : (esp_log_level_t)CONFIG_LOG_DEFAULT_LEVEL);
    }
}

static void card_power(bool on)
{
#if CONFIG_HUB_STORAGE_SD_POWER_GPIO >= 0
    /* Configure the pin once: gpio_config() reserves an output pin, and a second call on the same
     * pin logs "W gpio: conflict found for GPIO[45]" (a conflict with itself). The level is set
     * first, so the pin starts driving the wanted level. */
    static bool configured;
    gpio_set_level(CONFIG_HUB_STORAGE_SD_POWER_GPIO, on ? 0 : 1); /* P-MOSFET: low = powered */
    if (!configured) {
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << CONFIG_HUB_STORAGE_SD_POWER_GPIO,
            .mode = GPIO_MODE_OUTPUT,
        };
        configured = gpio_config(&io) == ESP_OK;
    }
#else
    (void)on;
#endif
}

static esp_err_t mount_card(void)
{
    card_power(true);
    vTaskDelay(pdMS_TO_TICKS(10)); /* let the card VDD settle */

    sd_pwr_ctrl_ldo_config_t ldo = {.ldo_chan_id = CONFIG_HUB_STORAGE_LDO_CHAN};
    esp_err_t err = sd_pwr_ctrl_new_on_chip_ldo(&ldo, &s.pwr);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SD IO power (LDO %d) failed: %s", CONFIG_HUB_STORAGE_LDO_CHAN, esp_err_to_name(err));
        return err;
    }

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = CONFIG_HUB_STORAGE_SD_FREQ_KHZ;
    host.pwr_ctrl_handle = s.pwr;

    /* Slot 0 uses the IO-MUX pins; only width/cd/wp matter (as in the Waveshare BSP). */
    const sdmmc_slot_config_t slot = {
        .cd = SDMMC_SLOT_NO_CD,
        .wp = SDMMC_SLOT_NO_WP,
        .width = 4,
        .flags = 0,
    };
    esp_vfs_fat_sdmmc_mount_config_t mc = VFS_FAT_MOUNT_DEFAULT_CONFIG();
    mc.format_if_mount_failed = false; /* never format somebody's card */
    mc.max_files = 4;
    mc.allocation_unit_size = 16 * 1024;

    quiet_sd_logs(true);
    err = esp_vfs_fat_sdmmc_mount(MOUNT, &host, &slot, &mc, &s.card);
    quiet_sd_logs(false);
    if (err != ESP_OK) {
        sd_pwr_ctrl_del_on_chip_ldo(s.pwr);
        s.pwr = NULL;
        card_power(false);
        return err;
    }
    return ESP_OK;
}

/* ------------------------------------------------------------------------- */
/* Files on the card                                                          */
/* ------------------------------------------------------------------------- */

static void path_join(char *out, size_t cap, const char *name)
{
    if (name[0] == '/') {
        snprintf(out, cap, "%s", name);
    } else {
        snprintf(out, cap, "%s/%s", MOUNT, name);
    }
}

static bool file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

/* The card failed a write (storage_files.c's gate): one line for the whole boot, from whichever task
 * sees it first; the log and the journal stop. true when the card is read-only. */
static bool report_read_only(void)
{
    if (!sf_read_only()) {
        return false;
    }
    if (!atomic_exchange(&s.ro_reported, true)) {
        char line[SF_READ_ONLY_TEXT_MAX];
        sf_read_only_text(line, sizeof line);
        atomic_store(&s.log_failed, true);
        atomic_store(&s.j_failed, true);
        ESP_LOGW(TAG, "%s", line);
    }
    return true;
}

static void make_dir(const char *name)
{
    char dir[64];
    path_join(dir, sizeof dir, name);
    if (!sf_make_dir(dir) && !sf_read_only()) {
        ESP_LOGW(TAG, "cannot create %s (%d)", dir, errno);
    }
}

/* logs/boot.cnt holds the number of the previous boot (text). */
static void write_boot_counter(const char *path, uint32_t n)
{
    char text[16];
    int len = snprintf(text, sizeof text, "%" PRIu32 "\n", n);
    if (sf_write_file(path, text, (size_t)len) != HUB_STORAGE_OK && !sf_read_only()) {
        ESP_LOGW(TAG, "cannot write %s (%d): the next boot gets number %05" PRIu32 " again", path, errno, n);
    }
}

static void write_example_profile(void)
{
    char path[64];
    path_join(path, sizeof path, EXAMPLE_NAME);
    if (sf_read_only() || file_exists(path)) {
        return;
    }
    static EXT_RAM_BSS_ATTR show_profile_t p; /* 2.1 KB, once per boot: in PSRAM like s_scratch */
    xSemaphoreTake(s.profile_lock, portMAX_DELAY);
    size_t n = sf_example_profile(&p, CONFIG_HUB_VENUE_NAME, s_profile_text, sizeof s_profile_text);
    if (n > 0 && sf_write_file(path, s_profile_text, n) == HUB_STORAGE_OK) {
        ESP_LOGI(TAG, "wrote %s (copy it to profile.ini and edit)", path);
    }
    xSemaphoreGive(s.profile_lock);
}

/* The direct-copies setting (ADR-0014) is not secret either: one line, a warning per refused value. */
static void log_direct(const hub_storage_direct_t *d)
{
    static const char *const rule[HUB_STORAGE_DIRECT_KEYS] = {
        "must be true, yes, on, 1, false, no, off or 0, set once",
        "must be a number from 1 to this build's cap, set once",
        "must be 1, 2 or 3, set once",
    };
    bool whole_file = false;
    for (int k = 0; k < HUB_STORAGE_DIRECT_KEYS; k++) {
        if (d->src[k] == HUB_STORAGE_VENUE_INVALID) {
            if (d->line[k] > 0) {
                ESP_LOGW(TAG, "control.ini line %d: [direct] %s %s (the build's default used)", d->line[k],
                         sf_direct_key((hub_storage_direct_key_t)k), rule[k]);
            } else {
                whole_file = true;
            }
        }
    }
    if (whole_file) {
        ESP_LOGW(TAG, "control.ini is larger than %d bytes: the build's direct-copies setting used",
                 SF_CONTROL_MAX_BYTES);
    }
    char copies[40] = "max_copies build default", frames[32] = "frames build default";
    if (d->src[HUB_STORAGE_DIRECT_KEY_MAX_COPIES] == HUB_STORAGE_VENUE_SET) {
        snprintf(copies, sizeof copies, "max_copies %u (control.ini)", (unsigned)d->max_copies);
    }
    if (d->src[HUB_STORAGE_DIRECT_KEY_FRAMES] == HUB_STORAGE_VENUE_SET) {
        snprintf(frames, sizeof frames, "frames %u (control.ini)", (unsigned)d->frames);
    }
    if (d->src[HUB_STORAGE_DIRECT_KEY_ON] == HUB_STORAGE_VENUE_SET) {
        ESP_LOGI(TAG, "control.ini: direct copies %s (control.ini), %s, %s", d->on ? "on" : "off", copies, frames);
    } else {
        ESP_LOGI(TAG, "control.ini: direct copies build default, %s, %s", copies, frames);
    }
}

/* The venue details are not secret: one line with the three, a warning per refused value. */
static void log_venue(const hub_storage_venue_t *v)
{
    if (v->rate_src == HUB_STORAGE_VENUE_INVALID && v->rate_line > 0) {
        ESP_LOGW(TAG, "control.ini line %d: [venue] %s must be 6, 9, 12, 18, 24, 36, 48 or 54 (Mbit/s), set once (%d used)",
                 v->rate_line, HUB_STORAGE_VENUE_RATE_KEY, v->multicast_rate);
    }
    ESP_LOGI(TAG, "control.ini: venue multicast_rate %u Mbit/s (%s)", (unsigned)v->multicast_rate,
             v->rate_src == HUB_STORAGE_VENUE_SET ? "control.ini" : "default");
    /* The hub's address: a line only when control.ini sets one (nothing new in the log otherwise). */
    if (v->hub_addr_src == HUB_STORAGE_VENUE_INVALID && v->hub_addr_line > 0) {
        hub_storage_hub_key_t k = (hub_storage_hub_key_t)v->hub_addr_key;
        ESP_LOGW(TAG, "control.ini line %d: [venue] %s %s (build's address used)", v->hub_addr_line,
                 hub_storage_hub_key_name(k), sf_hub_key_rule(k));
    } else if (v->hub_addr_src == HUB_STORAGE_VENUE_SET) {
        char ip[16], mask[16], gw[16];
        sf_ipv4_text(v->hub_ip, ip, sizeof ip);
        sf_ipv4_text(v->hub_netmask, mask, sizeof mask);
        sf_ipv4_text(v->hub_gw, gw, sizeof gw);
        if (v->hub_dhcp == HUB_STORAGE_HUB_DHCP_FIRST) {
            ESP_LOGI(TAG, "control.ini: hub address %s netmask %s gateway %s, DHCP first (this address after %u s)",
                     ip, mask, v->hub_gw ? gw : "none", (unsigned)v->hub_dhcp_wait_s);
        } else {
            ESP_LOGI(TAG, "control.ini: hub address %s netmask %s gateway %s, no DHCP", ip, mask,
                     v->hub_gw ? gw : "none");
        }
    }
    static const char *const rule[HUB_STORAGE_VENUE_FIELDS] = {
        "must be 1 to 32 bytes of UTF-8 without control characters, set once",
        "must be 1 to 64 bytes of UTF-8 without control characters, set once",
        "must be http:// or https:// with a host, 1 to 128 bytes of URI characters, set once",
    };
    const char *val[HUB_STORAGE_VENUE_FIELDS] = {v->wifi_name, v->name, v->url};
    const char *from[HUB_STORAGE_VENUE_FIELDS];
    bool whole_file = false;
    for (int f = 0; f < HUB_STORAGE_VENUE_FIELDS; f++) {
        from[f] = v->src[f] == HUB_STORAGE_VENUE_SET ? "control.ini" : "default";
        if (v->src[f] == HUB_STORAGE_VENUE_INVALID) {
            if (v->line[f] > 0) {
                ESP_LOGW(TAG, "control.ini line %d: [venue] %s %s (default \"%s\" used)", v->line[f],
                         sf_venue_key((hub_storage_venue_field_t)f), rule[f], val[f]);
            } else {
                whole_file = true;
            }
        }
    }
    if (whole_file) {
        ESP_LOGW(TAG, "control.ini is larger than %d bytes: default venue details used", SF_CONTROL_MAX_BYTES);
    }
    ESP_LOGI(TAG, "control.ini: venue wifi_name \"%s\" (%s), name \"%s\" (%s), url \"%s\" (%s)", val[0], from[0],
             val[1], from[1], val[2], from[2]);
}

/* control.ini: read once at mount (control.new when a write of the hub's address was cut before its last
 * step); the hub writes only the hub_* lines of [venue], on request, and never logs the PIN (docs/storage.md). */
static void read_control_ini(void)
{
    xSemaphoreTake(s.profile_lock, portMAX_DELAY);
    size_t n = 0;
    int line = 0;
    hub_storage_err_t r = sf_control_read(MOUNT, s_profile_text, SF_CONTROL_MAX_BYTES + 1, &n);
    hub_storage_venue_t venue;
    hub_storage_direct_t direct;
    if (r == HUB_STORAGE_OK) {
        s.pin_state = sf_parse_pin(s_profile_text, n, s.pin, sizeof s.pin, &line);
        sf_parse_venue(s_profile_text, n, &venue);
        sf_parse_direct(s_profile_text, n, DIRECT_COPIES_CAP, &direct);
    } else {
        s.pin_state = r == HUB_STORAGE_ERR_TOO_LARGE ? HUB_STORAGE_PIN_INVALID : HUB_STORAGE_PIN_NONE;
        sf_venue_defaults(&venue);
        sf_direct_defaults(&direct);
        for (int f = 0; r == HUB_STORAGE_ERR_TOO_LARGE && f < HUB_STORAGE_VENUE_FIELDS; f++) {
            venue.src[f] = HUB_STORAGE_VENUE_INVALID; /* line 0: the whole file */
        }
        if (r == HUB_STORAGE_ERR_TOO_LARGE) {
            venue.rate_src = HUB_STORAGE_VENUE_INVALID;
            venue.hub_addr_src = HUB_STORAGE_VENUE_INVALID;
        }
        for (int k = 0; r == HUB_STORAGE_ERR_TOO_LARGE && k < HUB_STORAGE_DIRECT_KEYS; k++) {
            direct.src[k] = HUB_STORAGE_VENUE_INVALID;
        }
    }
    /* The PIN does not stay in the shared buffer. In PSRAM the zeros may sit in the cache for a while; the CPU
     * reads them, and the SD driver writes the cache back before any DMA from the buffer. */
    memset(s_profile_text, 0, n);
    xSemaphoreGive(s.profile_lock);
    s.venue = venue;
    s.direct = direct;
    atomic_store(&s.venue_read, true);
    log_venue(&venue);
    log_direct(&direct);

    if (s.pin_state == HUB_STORAGE_PIN_SET) {
        ESP_LOGI(TAG, "control.ini: PIN set");
    } else if (s.pin_state == HUB_STORAGE_PIN_INVALID) {
        if (line > 0) {
            ESP_LOGW(TAG, "control.ini line %d: pin must be 6 to 12 digits, set once (no PIN set)", line);
        } else {
            ESP_LOGW(TAG, "control.ini is larger than %d bytes (no PIN set)", SF_CONTROL_MAX_BYTES);
        }
    } else if (r == HUB_STORAGE_OK) {
        ESP_LOGI(TAG, "control.ini: no pin in [control] (no PIN set)");
    } else if (r != HUB_STORAGE_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "cannot read control.ini (%s): no PIN set", hub_storage_err_name(r));
    }
}

/* ------------------------------------------------------------------------- */
/* Log writer (core 1, low priority: never in the audio path)                 */
/* ------------------------------------------------------------------------- */

typedef struct {
    const char *what; /* for the warnings */
    sf_out_t out;     /* the file (storage_files.c: every write is checked) */
    atomic_uint *written;
    atomic_uint *dropped;
    atomic_bool *failed;
} out_file_t;

/* A write to the file failed and it is closed. A card that cannot be written gets its one line for
 * the boot (report_read_only); anything else (a full card) stops this file only. */
static void out_failed(out_file_t *o, const char *path, const char *doing)
{
    int err = errno;
    atomic_store(o->failed, true);
    if (!report_read_only()) {
        ESP_LOGW(TAG, "cannot %s %s (errno %d): %s stopped", doing, path, err, o->what);
    }
}

static void out_open(out_file_t *o, const char *path, const char *first_line)
{
    if (!sf_out_open(&o->out, path, first_line)) {
        out_failed(o, path, "open");
    }
}

static void out_write(out_file_t *o, const char *line)
{
    if (o->out.f == NULL) {
        atomic_fetch_add(o->dropped, 1);
        return;
    }
    if (!sf_out_line(&o->out, line, atomic_load(o->dropped))) {
        atomic_fetch_add(o->dropped, 1);
        out_failed(o, o->out.path, "write to");
        return;
    }
    atomic_fetch_add(o->written, 1);
}

static void out_sync(out_file_t *o)
{
    if (!sf_out_sync(&o->out)) {
        out_failed(o, o->out.path, "write to");
    }
}

static void writer_task(void *arg)
{
    char line[LINE_MAX_LEN];
    out_file_t csv = {.what = "metrics logging", .written = &s.written, .dropped = &s.dropped,
                      .failed = &s.log_failed};
    out_file_t jnl = {.what = "journal", .written = &s.j_written, .dropped = &s.j_dropped, .failed = &s.j_failed};
    out_open(&csv, s.log_path, s.header);
    sf_journal_header(line, sizeof line, s.boot_counter);
    out_open(&jnl, s.journal_path, line);
    out_sync(&csv); /* the two headers reach the card now: a card that cannot write shows here */
    out_sync(&jnl);

    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        /* Journal first: rare lines, each batch goes to the card at once. */
        while (xQueueReceive(s.jq, line, 0) == pdTRUE) {
            out_write(&jnl, line);
        }
        out_sync(&jnl);
        bool got_csv = false;
        while (xQueueReceive(s.q, line, 0) == pdTRUE) {
            got_csv = true;
            out_write(&csv, line);
            if (csv.out.pending >= FLUSH_EVERY) {
                out_sync(&csv);
            }
        }
        if (!got_csv) {
            out_sync(&csv); /* no new CSV line since the last wake-up (at most 1 s) */
        }
    }
}

static bool enqueue(QueueHandle_t q, const char *buf, atomic_uint *dropped)
{
    if (xQueueSend(q, buf, 0) != pdTRUE) {
        atomic_fetch_add(dropped, 1);
        return false;
    }
    xTaskNotifyGive(s.writer);
    return true;
}

static void start_writer(void)
{
    if (report_read_only()) {
        return; /* the card failed a write at mount: no log, no journal (both marked failed) */
    }
    s.q = xQueueCreate(CONFIG_HUB_STORAGE_LOG_QUEUE_LEN, LINE_MAX_LEN);
    s.jq = xQueueCreate(CONFIG_HUB_STORAGE_JOURNAL_QUEUE_LEN, LINE_MAX_LEN);
    if (s.q == NULL || s.jq == NULL ||
        xTaskCreatePinnedToCore(writer_task, "sd_log", WRITER_STACK, NULL, CONFIG_HUB_STORAGE_TASK_PRIORITY,
                                &s.writer, 1) != pdPASS) {
        ESP_LOGW(TAG, "no memory for the log writer: metrics logging and journal disabled");
        atomic_store(&s.log_failed, true);
        atomic_store(&s.j_failed, true);
        return;
    }
    atomic_store(&s.writer_ready, true);
    ESP_LOGI(TAG, "black-box log: %s, journal: %s", s.log_path, s.journal_path);
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */

void hub_storage_set_log_header(const char *header)
{
    if (header && header[0]) {
        s.header = header;
    }
}

esp_err_t hub_storage_start(void)
{
    if (atomic_load(&s.mounted)) {
        return ESP_OK;
    }
    if (s.profile_lock == NULL) {
        s.profile_lock = xSemaphoreCreateMutex();
    }
    esp_err_t err = mount_card();
    if (err == ESP_FAIL) {
        /* The card answered and FatFs found nothing to mount (esp_vfs_fat_sdmmc_mount() gives ESP_FAIL
         * for that and the card's own errors for a card that does not answer). ESP-IDF's FatFs has no
         * exFAT (FF_FS_EXFAT 0), which is how cards over 32 GB are sold. */
        ESP_LOGW(TAG, "%s", SF_NO_FAT32_TEXT);
        return ESP_ERR_NOT_FOUND;
    }
    if (err != ESP_OK) {
        ESP_LOGI(TAG, "no microSD card (%s): built-in profile, no PIN, no black-box log, no journal",
                 esp_err_to_name(err));
        return ESP_ERR_NOT_FOUND;
    }
    atomic_store(&s.mounted, true);
    ESP_LOGI(TAG, "microSD mounted at %s: %s, %" PRIu64 " MB", MOUNT, s.card->cid.name,
             (uint64_t)s.card->csd.capacity * s.card->csd.sector_size / (1024u * 1024u));

    /* Reads first: on a card that cannot write, the first write takes the SD driver about 5 s to
     * give up, and the card may not answer reads after it (docs/storage.md "A card that cannot be
     * written"). */
    char cnt_path[64];
    path_join(cnt_path, sizeof cnt_path, "logs/boot.cnt");
    read_control_ini();
    s.boot_counter = (sf_boot_counter_read(cnt_path) + 1) % 100000u;
    snprintf(s.log_path, sizeof s.log_path, "%s/logs/%05" PRIu32 ".csv", MOUNT, s.boot_counter);
    snprintf(s.journal_path, sizeof s.journal_path, "%s/journal/%05" PRIu32 ".txt", MOUNT, s.boot_counter);

    /* Writes: each one passes storage_files.c's gate; after the first that the card fails, the rest
     * return at once without touching the card. */
    sf_writes_reset();
    make_dir("logs");
    make_dir("profiles");
    make_dir("journal");
    int fixed = 0;
    if (!sf_read_only()) {
        fixed = sf_recover(MOUNT, "profile") + sf_recover(MOUNT, "kit") + sf_recover(MOUNT, "control") +
                sf_recover(LIB_DIR, NULL);
    }
    if (fixed > 0) {
        ESP_LOGW(TAG, "finished or undid %d interrupted profile, kit.ini or control.ini write(s)", fixed);
    }
    write_boot_counter(cnt_path, s.boot_counter);
    write_example_profile();
    start_writer();
    return ESP_OK;
}

bool hub_storage_ready(void)
{
    return atomic_load(&s.mounted);
}

bool hub_storage_load_profile(const char *name, show_profile_t *out, char *err, size_t err_len)
{
    const char *file = name ? name : "profile.ini";
    if (!atomic_load(&s.mounted)) {
        snprintf(err, err_len, "no microSD card");
        return false;
    }
    char path[96];
    path_join(path, sizeof path, file);

    /* Under the lock: an atomic replace (hub_storage_profile_select) removes the old file. */
    xSemaphoreTake(s.profile_lock, portMAX_DELAY);
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        xSemaphoreGive(s.profile_lock);
        snprintf(err, err_len, "%s not found on the microSD card", file);
        return false;
    }
    size_t n = fread(s_profile_text, 1, PROFILE_MAX + 1, f);
    fclose(f);
    bool ok = false;
    if (n > PROFILE_MAX) {
        snprintf(err, err_len, "%s is larger than %d bytes", file, PROFILE_MAX);
    } else {
        s_profile_text[n] = '\0';
        show_parse_result_t res;
        ok = show_profile_parse(s_profile_text, n, out, &res);
        if (!ok) {
            if (res.line > 0) {
                snprintf(err, err_len, "%s line %d: %s", file, res.line, res.message);
            } else {
                snprintf(err, err_len, "%s: %s", file, res.message);
            }
        } else if (res.warnings) {
            ESP_LOGW(TAG, "%s: %u unknown key(s)/section(s) ignored", file, res.warnings);
        }
    }
    xSemaphoreGive(s.profile_lock);
    return ok;
}

void hub_storage_log_line(const char *line)
{
    if (!atomic_load(&s.writer_ready) || line == NULL || atomic_load(&s.log_failed)) {
        return;
    }
    char buf[LINE_MAX_LEN];
    size_t n = strnlen(line, LINE_MAX_LEN - 1);
    memcpy(buf, line, n);
    buf[n] = '\0';
    enqueue(s.q, buf, &s.dropped);
}

void hub_storage_get_stats(hub_storage_stats_t *out)
{
    memset(out, 0, sizeof *out);
    out->mounted = atomic_load(&s.mounted);
    out->boot_counter = s.boot_counter;
    out->lines_written = atomic_load(&s.written);
    out->lines_dropped = atomic_load(&s.dropped);
    out->log_failed = atomic_load(&s.log_failed);
    if (out->mounted && s.card) {
        out->card_bytes = (uint64_t)s.card->csd.capacity * s.card->csd.sector_size;
    }
    out->journal_written = atomic_load(&s.j_written);
    out->journal_dropped = atomic_load(&s.j_dropped);
    out->journal_failed = atomic_load(&s.j_failed);
    out->card_read_only = sf_read_only();
}

/* ---- profile library ---- */

static bool take_lock(void)
{
    return s.profile_lock != NULL && xSemaphoreTake(s.profile_lock, pdMS_TO_TICKS(LOCK_WAIT_MS)) == pdTRUE;
}

/* A library name, or (allow_live) "profile.ini" for the live file. */
static hub_storage_err_t resolve(const char *name, bool allow_live, char *path, size_t cap)
{
    if (allow_live && name != NULL && strcmp(name, LIVE_NAME) == 0) {
        snprintf(path, cap, "%s/%s", MOUNT, LIVE_NAME);
    } else if (hub_storage_profile_name_ok(name)) {
        snprintf(path, cap, "%s/%s", LIB_DIR, name);
    } else {
        return HUB_STORAGE_ERR_BAD_NAME;
    }
    return atomic_load(&s.mounted) ? HUB_STORAGE_OK : HUB_STORAGE_ERR_NO_CARD;
}

hub_storage_err_t hub_storage_profile_list(hub_storage_profile_info_t *out, int max, int *total)
{
    int unused;
    if (total == NULL) {
        total = &unused;
    }
    *total = 0;
    if (!atomic_load(&s.mounted)) {
        return HUB_STORAGE_ERR_NO_CARD;
    }
    if (!take_lock()) {
        return HUB_STORAGE_ERR_BUSY;
    }
    hub_storage_err_t r = sf_list(LIB_DIR, out, max, total);
    xSemaphoreGive(s.profile_lock);
    return r;
}

hub_storage_err_t hub_storage_profile_read(const char *name, char *buf, size_t cap, size_t *len)
{
    size_t unused;
    if (len == NULL) {
        len = &unused;
    }
    *len = 0;
    if (buf != NULL && cap > 0) {
        buf[0] = '\0';
    }
    char path[SF_PATH_MAX];
    hub_storage_err_t r = resolve(name, true, path, sizeof path);
    if (r != HUB_STORAGE_OK) {
        return r;
    }
    if (buf == NULL) {
        return HUB_STORAGE_ERR_TOO_LARGE;
    }
    if (!take_lock()) {
        return HUB_STORAGE_ERR_BUSY;
    }
    r = sf_read(path, buf, cap, len);
    xSemaphoreGive(s.profile_lock);
    return r;
}

hub_storage_err_t hub_storage_profile_load(const char *name, show_profile_t *out, int *line, char *msg,
                                           size_t msg_len)
{
    if (line) {
        *line = 0;
    }
    if (msg && msg_len) {
        msg[0] = '\0';
    }
    char path[SF_PATH_MAX];
    hub_storage_err_t r = resolve(name, true, path, sizeof path);
    if (r != HUB_STORAGE_OK) {
        return r;
    }
    if (!take_lock()) {
        return HUB_STORAGE_ERR_BUSY;
    }
    size_t n = 0;
    unsigned warnings = 0;
    r = sf_read(path, s_profile_text, sizeof s_profile_text, &n);
    if (r == HUB_STORAGE_OK) {
        r = sf_check_profile(s_profile_text, n, out, line, msg, msg_len, &warnings);
    } else if (r == HUB_STORAGE_ERR_TOO_LARGE && msg && msg_len) {
        snprintf(msg, msg_len, "larger than %d bytes", PROFILE_MAX);
    }
    xSemaphoreGive(s.profile_lock);
    if (warnings) {
        ESP_LOGW(TAG, "%s: %u unknown key(s)/section(s) ignored", name, warnings);
    }
    return r;
}

hub_storage_err_t hub_storage_profile_save(const char *name, const char *text, size_t len, int *line, char *msg,
                                           size_t msg_len)
{
    if (line) {
        *line = 0;
    }
    if (msg && msg_len) {
        msg[0] = '\0';
    }
    char path[SF_PATH_MAX];
    hub_storage_err_t r = resolve(name, false, path, sizeof path);
    if (r != HUB_STORAGE_OK) {
        return r;
    }
    if (text == NULL) {
        text = "";
        len = 0;
    }
    if (!take_lock()) {
        return HUB_STORAGE_ERR_BUSY;
    }
    r = sf_check_profile(text, len, &s_scratch, line, msg, msg_len, NULL);
    if (r == HUB_STORAGE_OK) {
        r = sf_replace(LIB_DIR, name, text, len);
    }
    xSemaphoreGive(s.profile_lock);
    report_read_only();
    if (r == HUB_STORAGE_OK) {
        ESP_LOGI(TAG, "profiles/%s saved (%u bytes)", name, (unsigned)len);
    } else if (r == HUB_STORAGE_ERR_IO) {
        ESP_LOGW(TAG, "profiles/%s not saved: the card failed the write", name);
    }
    return r;
}

hub_storage_err_t hub_storage_profile_delete(const char *name)
{
    char path[SF_PATH_MAX];
    hub_storage_err_t r = resolve(name, false, path, sizeof path);
    if (r != HUB_STORAGE_OK) {
        return r;
    }
    if (!take_lock()) {
        return HUB_STORAGE_ERR_BUSY;
    }
    r = sf_remove(path);
    xSemaphoreGive(s.profile_lock);
    report_read_only();
    if (r == HUB_STORAGE_OK) {
        ESP_LOGI(TAG, "profiles/%s deleted", name);
    }
    return r;
}

hub_storage_err_t hub_storage_profile_select(const char *name)
{
    char path[SF_PATH_MAX];
    hub_storage_err_t r = resolve(name, false, path, sizeof path);
    if (r != HUB_STORAGE_OK) {
        return r;
    }
    if (!take_lock()) {
        return HUB_STORAGE_ERR_BUSY;
    }
    size_t n = 0;
    r = sf_read(path, s_profile_text, sizeof s_profile_text, &n);
    if (r == HUB_STORAGE_OK) {
        r = sf_replace(MOUNT, LIVE_NAME, s_profile_text, n);
    }
    xSemaphoreGive(s.profile_lock);
    report_read_only();
    if (r == HUB_STORAGE_OK) {
        ESP_LOGI(TAG, "profiles/%s copied to profile.ini", name);
    } else if (r == HUB_STORAGE_ERR_IO) {
        ESP_LOGW(TAG, "profiles/%s not copied to profile.ini: the card failed", name);
    }
    return r;
}

/* ---- kit.ini (the settings the hub writes) ---- */

hub_storage_err_t hub_storage_kit_read(char *buf, size_t cap, size_t *len)
{
    size_t unused;
    if (len == NULL) {
        len = &unused;
    }
    *len = 0;
    if (buf == NULL || cap == 0) {
        return HUB_STORAGE_ERR_TOO_LARGE;
    }
    buf[0] = '\0';
    if (!atomic_load(&s.mounted)) {
        return HUB_STORAGE_ERR_NO_CARD;
    }
    if (!take_lock()) {
        return HUB_STORAGE_ERR_BUSY;
    }
    hub_storage_err_t r = sf_kit_read(MOUNT, buf, cap, len);
    xSemaphoreGive(s.profile_lock);
    return r;
}

hub_storage_err_t hub_storage_kit_write(const char *text, size_t len)
{
    if (len > HUB_STORAGE_KIT_MAX_BYTES) {
        return HUB_STORAGE_ERR_TOO_LARGE;
    }
    if (!atomic_load(&s.mounted)) {
        return HUB_STORAGE_ERR_NO_CARD;
    }
    if (!take_lock()) {
        return HUB_STORAGE_ERR_BUSY;
    }
    hub_storage_err_t r = sf_kit_write(MOUNT, text, len);
    xSemaphoreGive(s.profile_lock);
    report_read_only();
    if (r == HUB_STORAGE_OK) {
        ESP_LOGI(TAG, "kit.ini saved (%u bytes)", (unsigned)len);
    } else if (r == HUB_STORAGE_ERR_IO) {
        ESP_LOGW(TAG, "kit.ini not saved: the card failed the write");
    }
    return r;
}

/* ---- control.ini and journal ---- */

hub_storage_hub_addr_err_t hub_storage_set_hub_address(const hub_storage_hub_addr_t *addr, bool no_film_playing,
                                                       hub_storage_hub_key_t *bad_key)
{
    hub_storage_hub_key_t unused;
    if (bad_key == NULL) {
        bad_key = &unused;
    }
    *bad_key = HUB_STORAGE_HUB_KEYS;
    if (!no_film_playing) {
        return HUB_STORAGE_HUB_ADDR_ON_AIR;
    }
    *bad_key = hub_storage_hub_addr_check(addr);
    if (*bad_key != HUB_STORAGE_HUB_KEYS) {
        return HUB_STORAGE_HUB_ADDR_INVALID;
    }
    if (!atomic_load(&s.mounted)) {
        return HUB_STORAGE_HUB_ADDR_NO_CARD;
    }
    if (!take_lock()) {
        return HUB_STORAGE_HUB_ADDR_BUSY;
    }
    hub_storage_hub_addr_err_t r = sf_hub_addr_write(MOUNT, addr, true, bad_key);
    xSemaphoreGive(s.profile_lock);
    report_read_only();
    if (r == HUB_STORAGE_HUB_ADDR_OK && (addr == NULL || addr->ip == 0)) {
        ESP_LOGI(TAG, "control.ini: hub address cleared (the build's way from the next start)");
    } else if (r == HUB_STORAGE_HUB_ADDR_OK) {
        char ip[16], mask[16];
        sf_ipv4_text(addr->ip, ip, sizeof ip);
        sf_ipv4_text(addr->netmask, mask, sizeof mask);
        ESP_LOGI(TAG, "control.ini: hub address %s netmask %s saved (from the next start)", ip, mask);
    } else {
        ESP_LOGW(TAG, "control.ini: hub address not saved (%s)", hub_storage_hub_addr_err_name(r));
    }
    return r;
}

hub_storage_pin_t hub_storage_get_pin(char *out, size_t cap)
{
    if (out != NULL && cap > 0) {
        out[0] = '\0';
    }
    if (s.pin_state != HUB_STORAGE_PIN_SET) {
        return s.pin_state;
    }
    if (out == NULL || cap < HUB_STORAGE_PIN_MAX + 1) {
        return HUB_STORAGE_PIN_NONE;
    }
    memcpy(out, s.pin, strlen(s.pin) + 1);
    return HUB_STORAGE_PIN_SET;
}

void hub_storage_get_venue(hub_storage_venue_t *out)
{
    if (out == NULL) {
        return;
    }
    if (atomic_load(&s.venue_read)) {
        *out = s.venue; /* written once, before venue_read */
    } else {
        sf_venue_defaults(out); /* before the mount, or no card */
    }
}

void hub_storage_get_direct(hub_storage_direct_t *out)
{
    if (out == NULL) {
        return;
    }
    if (atomic_load(&s.venue_read)) {
        *out = s.direct; /* written once, before venue_read */
    } else {
        sf_direct_defaults(out); /* before the mount, or no card */
    }
}

bool hub_storage_journal_line(const char *text)
{
    if (!atomic_load(&s.writer_ready) || text == NULL || atomic_load(&s.j_failed)) {
        return false;
    }
    char buf[LINE_MAX_LEN];
    sf_journal_format(buf, sizeof buf, esp_log_timestamp(), text);
    return enqueue(s.jq, buf, &s.j_dropped);
}
