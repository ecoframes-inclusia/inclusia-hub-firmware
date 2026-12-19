/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* enc_wire: the SPI wire test of the hub <-> encoder link, both ends (docs/p4-enc.md section 8). */
#include "enc_wire.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/spi_slave.h"
#include "enc_link.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"

static const char *TAG = "enc_wire";

#define WIRE_HOST     SPI2_HOST
#define WIRE_BLOCK_US 5000
#define REPORTER_PRIO 1 /* the console lines: only when nothing else runs */

static enc_wire_cfg_t s_cfg;

static uint32_t report_us_of(const enc_wire_cfg_t *c)
{
    return (c->report_s ? c->report_s : 10u) * 1000000u;
}

static uint32_t report_us(void)
{
    return report_us_of(&s_cfg);
}

/* DMA buffers: internal RAM, cache-line aligned, so the SPI driver never copies them. */
uint8_t *enc_wire_dma_buf(void)
{
    return heap_caps_aligned_calloc(ENC_LINK_WIRE_ALIGN, 1, ENC_LINK_MAX_XFER, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
}

static uint32_t sum_bad(const uint32_t *bad)
{
    uint32_t n = 0;
    for (int i = 1; i < ENC_LINK_E_COUNT; i++) {
        n += bad[i];
    }
    return n;
}

/* ---- master ------------------------------------------------------------------------------- */

static TaskHandle_t s_master_task;

/*
 * MISO bit-shift diagnostic (bench 2026-10-25: at 40 MHz MOSI was clean but every reply failed on magic). If the
 * MISO path is longer than half an SCLK period but shorter than one and a half, the master samples each bit one
 * period late: the reply arrives whole, shifted by one bit. Every REALIGN_EVERY-th bad reply is rebuilt shifted by
 * -1 (one bit early), +1 or +2 bits (late), the unknown edge bits filled both ways, and parsed again (CRC included).
 * Counts per shift in the master line ("realign"); at 20 MHz there are no bad replies and nothing is tried.
 */
#define REALIGN_EVERY 16
static const int8_t REALIGN_SHIFT[] = {-1, 1, 2};
#define REALIGN_N (sizeof REALIGN_SHIFT / sizeof REALIGN_SHIFT[0])

static bool realign_ok(const uint8_t *rx, uint8_t *tmp, size_t L, int s)
{
    const unsigned k = (unsigned)(s < 0 ? -s : s);
    for (unsigned fill = 0; fill < (1u << k); fill++) {
        if (s > 0) { /* late: frame bit j is rx bit j + k */
            for (size_t i = 0; i + 1 < L; i++) {
                tmp[i] = (uint8_t)((rx[i] << k) | (rx[i + 1] >> (8 - k)));
            }
            tmp[L - 1] = (uint8_t)((rx[L - 1] << k) | fill);
        } else { /* early: frame bit j is rx bit j - k */
            tmp[0] = (uint8_t)((fill << (8 - k)) | (rx[0] >> k));
            for (size_t i = 1; i < L; i++) {
                tmp[i] = (uint8_t)((rx[i - 1] << (8 - k)) | (rx[i] >> k));
            }
        }
        enc_link_b2a_hdr_t r;
        const uint8_t *pl = NULL;
        if (enc_link_b2a_parse(tmp, L, &r, &pl) == ENC_LINK_OK) {
            return true;
        }
    }
    return false;
}

/* What the master line prints: copied by the timing task, printed by the reporter. */
typedef struct {
    int64_t t_s;
    unsigned L;
    bool present;
    enc_link_a_stats_t st;
    uint64_t pat_bytes, pat_bits, errors;
    uint32_t late, spi_err, bad, pat_len_bad, b_rx_bad, b_rx_gaps, xfer_avg, xfer_max, depth;
    uint32_t realign_tried, realign_hits[REALIGN_N];
} master_snap_t;

static master_snap_t s_msnap;
static atomic_bool s_msnap_busy;
static TaskHandle_t s_mrep_task;

static void master_reporter(void *arg)
{
    const enc_wire_cfg_t *c = &s_cfg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const master_snap_t *s = &s_msnap;
        ESP_LOGI(TAG,
                 "ENC_LINK_WIRE master t=%" PRId64 "s khz=%" PRIu32 " ch=%u L=%u state=%s blocks=%" PRIu32
                 " not_ready=%" PRIu32 " late=%" PRIu32 " spi_err=%" PRIu32 " bad=%" PRIu32 " (short %" PRIu32
                 " magic %" PRIu32 " version %" PRIu32 " hdr %" PRIu32 " length %" PRIu32 " crc %" PRIu32
                 " format %" PRIu32 ") pat_bytes=%" PRIu64 " pat_bits=%" PRIu64 " pat_len=%" PRIu32
                 " ack_miss=%" PRIu32 " reply_gaps=%" PRIu32 " b_restarts=%" PRIu32 " sessions=%" PRIu32
                 " | encoder rx_bad=%" PRIu32 " rx_gaps=%" PRIu32 " depth=%" PRIu32 " | xfer_us avg=%" PRIu32
                 " max=%" PRIu32 " | realign tried=%" PRIu32 " early1=%" PRIu32 " late1=%" PRIu32 " late2=%" PRIu32
                 " | errors=%" PRIu64 "%s",
                 s->t_s, c->clock_hz / 1000u, c->channels, s->L, s->present ? "present" : "absent", s->st.blocks,
                 s->st.not_ready, s->late, s->spi_err, s->bad, s->st.replies_bad[ENC_LINK_E_SHORT],
                 s->st.replies_bad[ENC_LINK_E_MAGIC], s->st.replies_bad[ENC_LINK_E_VERSION],
                 s->st.replies_bad[ENC_LINK_E_HDR], s->st.replies_bad[ENC_LINK_E_LENGTH],
                 s->st.replies_bad[ENC_LINK_E_CRC], s->st.replies_bad[ENC_LINK_E_FORMAT], s->pat_bytes, s->pat_bits,
                 s->pat_len_bad, s->st.ack_miss, s->st.reply_gaps, s->st.b_restarts, s->st.sessions, s->b_rx_bad,
                 s->b_rx_gaps, s->depth, s->xfer_avg, s->xfer_max, s->realign_tried, s->realign_hits[0],
                 s->realign_hits[1], s->realign_hits[2], s->errors, s->errors == 0 && s->present ? " CLEAN" : "");
        atomic_store(&s_msnap_busy, false);
    }
}

static void master_tick(void *arg)
{
    xTaskNotifyGive(s_master_task);
}

static void master_task(void *arg)
{
    const enc_wire_cfg_t *c = &s_cfg;
    /* L here is what is clocked: the frame (enc_link_xfer_len) rounded up to the cache line (enc_link_wire_len, so
     * the SPI driver never copies the RX buffer); the slave's replies fill the same length. */
    const size_t L = enc_link_wire_len(c->channels);
    uint8_t *tx = enc_wire_dma_buf();
    uint8_t *rx = enc_wire_dma_buf();
    uint8_t *realign_buf = heap_caps_malloc(ENC_LINK_MAX_XFER, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint32_t realign_tried = 0, realign_hits[REALIGN_N] = {0}, bad_seen = 0;
    spi_device_handle_t dev = NULL;
    const spi_bus_config_t bus = {
        .sclk_io_num = c->sclk_gpio,
        .mosi_io_num = c->mosi_gpio,
        .miso_io_num = c->miso_gpio,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = ENC_LINK_MAX_XFER,
    };
    const spi_device_interface_config_t dc = {
        .mode = 0,
        .clock_speed_hz = (int)c->clock_hz,
        .spics_io_num = c->cs_gpio,
        .queue_size = 1,
        .input_delay_ns = (int)c->input_delay_ns,
    };
    esp_err_t err = (tx && rx && L) ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = spi_bus_initialize(WIRE_HOST, &bus, SPI_DMA_CH_AUTO);
    }
    if (err == ESP_OK) {
        err = spi_bus_add_device(WIRE_HOST, &dc, &dev);
    }
    if (err == ESP_OK) {
        int khz = 0;
        spi_device_get_actual_freq(dev, &khz);
        ESP_LOGI(TAG, "ENC_LINK_WIRE master start: SPI2 SCLK %d MOSI %d MISO %d CS %d B_READY %d, %" PRIu32
                      " Hz asked, %d kHz real, input delay %" PRIu32 " ns, %u channels, L %u bytes (frame %u), CRC "
                      "selftest %s; lines from a reporter task",
                 c->sclk_gpio, c->mosi_gpio, c->miso_gpio, c->cs_gpio, c->ready_gpio, c->clock_hz, khz,
                 c->input_delay_ns, c->channels, (unsigned)L, (unsigned)enc_link_xfer_len(c->channels),
                 enc_link_crc32_selftest() ? "ok" : "FAILED");
    } else {
        ESP_LOGE(TAG, "ENC_LINK_WIRE master start FAILED: %s (a full-duplex clock above the GPIO matrix limit for "
                      "this input delay is refused: lower the clock or the input delay)",
                 esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    const gpio_config_t rc = {
        .pin_bit_mask = 1ull << c->ready_gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&rc);
    memset(tx, 0, ENC_LINK_MAX_XFER);

    enc_link_a_t a;
    enc_link_a_init(&a, c->channels, (uint16_t)esp_random());
    uint64_t pat_bytes = 0, pat_bits = 0;
    uint32_t late = 0, spi_err = 0, b_rx_bad = 0, b_rx_gaps = 0, b_boot = 0, xfer_max = 0, pat_len_bad = 0, depth = 0;
    uint64_t xfer_sum = 0;
    uint32_t xfer_n = 0;
    int64_t last_end = 0;
    const int64_t t_start = esp_timer_get_time();
    int64_t next_report = t_start + report_us();

    esp_timer_handle_t tmr;
    const esp_timer_create_args_t ta = {.callback = master_tick, .name = "enc_wire"};
    esp_timer_create(&ta, &tmr);
    esp_timer_start_periodic(tmr, WIRE_BLOCK_US);

    for (;;) {
        uint32_t n = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        if (n == 0) {
            continue;
        }
        if (n > 1) {
            late += n - 1;
        }
        enc_link_a2b_hdr_t h = {
            .type = ENC_A2B_PATTERN,
            .frames = ENC_LINK_BLOCK_FRAMES,
            .payload_len = (uint16_t)(c->channels * ENC_LINK_CHANNEL_BYTES),
            .pos = (uint64_t)a.st.blocks * ENC_LINK_BLOCK_FRAMES,
        };
        enc_link_a_next(&a, &h);
        enc_link_pattern_fill(enc_link_payload(tx), h.payload_len, ENC_LINK_PATTERN_SEED_A, h.seq);
        enc_link_a2b_seal(tx, L, &h);

        /* B_READY low = ready; not trusted until the slave's ISR has had time to reload after the last transaction.
         * Wait for it only while the encoder is present. */
        while (esp_timer_get_time() - last_end < ENC_WIRE_READY_SETTLE_US) {
            esp_rom_delay_us(10);
        }
        bool ready = gpio_get_level(c->ready_gpio) == 0;
        if (!ready && a.state == ENC_A_PRESENT) {
            const int64_t t0 = esp_timer_get_time();
            while (!ready && esp_timer_get_time() - t0 < ENC_LINK_READY_WAIT_US) {
                esp_rom_delay_us(10);
                ready = gpio_get_level(c->ready_gpio) == 0;
            }
        }
        if (!ready) {
            enc_link_a_not_ready(&a);
        } else {
            spi_transaction_t t = {.flags = SPI_TRANS_DMA_BUFFER_ALIGN_MANUAL, .length = L * 8, .tx_buffer = tx,
                                   .rx_buffer = rx};
            const int64_t t0 = esp_timer_get_time();
            err = spi_device_transmit(dev, &t);
            last_end = esp_timer_get_time();
            const uint32_t us = (uint32_t)(last_end - t0);
            xfer_sum += us;
            xfer_n++;
            if (us > xfer_max) {
                xfer_max = us;
            }
            enc_link_b2a_hdr_t r = {0};
            const uint8_t *pl = NULL;
            enc_link_err_t e = ENC_LINK_E_SHORT;
            if (err != ESP_OK) {
                spi_err++;
            } else {
                e = enc_link_b2a_parse(rx, L, &r, &pl);
                if (e != ENC_LINK_OK && realign_buf != NULL && (bad_seen++ % REALIGN_EVERY) == 0) {
                    realign_tried++;
                    for (size_t k = 0; k < REALIGN_N; k++) {
                        realign_hits[k] += realign_ok(rx, realign_buf, L, REALIGN_SHIFT[k]) ? 1u : 0u;
                    }
                }
            }
            if (e == ENC_LINK_OK) {
                if (r.type == ENC_B2A_PATTERN) {
                    if (r.payload_len != enc_link_payload_room(L)) {
                        pat_len_bad++;
                    }
                    enc_link_pattern_check_t pc;
                    if (enc_link_pattern_check(pl, r.payload_len, ENC_LINK_PATTERN_SEED_B, r.seq, &pc)) {
                        pat_bytes += pc.bad_bytes;
                        pat_bits += pc.bad_bits;
                    }
                }
                b_rx_bad = r.rx_bad;
                b_rx_gaps = r.rx_gaps;
                b_boot = r.boot_id;
                depth = r.queue_depth ? r.queue_depth : 1u;
            }
            const uint32_t restarts = a.st.b_restarts;
            if (enc_link_a_sent(&a, e, e == ENC_LINK_OK ? &r : NULL)) {
                /* Rare (a state change): logged here, a short line. */
                ESP_LOGI(TAG, "ENC_LINK_WIRE master: encoder %s%s (boot %04" PRIx32 ")",
                         a.state == ENC_A_PRESENT ? "present" : "ABSENT",
                         a.st.b_restarts != restarts ? ", it restarted" : "", b_boot);
            }
        }
        if (!ready && a.st.absent_events == 0 && a.st.not_ready == 1) {
            ESP_LOGI(TAG, "ENC_LINK_WIRE master: B_READY high, waiting for the encoder");
        }

        const int64_t now = esp_timer_get_time();
        if (now >= next_report) {
            next_report += report_us();
            if (!atomic_load(&s_msnap_busy)) {
                master_snap_t *s = &s_msnap;
                s->t_s = (now - t_start) / 1000000;
                s->L = (unsigned)L;
                s->present = a.state == ENC_A_PRESENT;
                s->st = a.st;
                s->bad = sum_bad(a.st.replies_bad);
                s->pat_bytes = pat_bytes;
                s->pat_bits = pat_bits;
                s->late = late;
                s->spi_err = spi_err;
                s->pat_len_bad = pat_len_bad;
                s->b_rx_bad = b_rx_bad;
                s->b_rx_gaps = b_rx_gaps;
                s->depth = depth;
                s->xfer_avg = xfer_n ? (uint32_t)(xfer_sum / xfer_n) : 0u;
                s->xfer_max = xfer_max;
                s->realign_tried = realign_tried;
                memcpy(s->realign_hits, realign_hits, sizeof realign_hits);
                s->errors = (uint64_t)s->bad + pat_bytes + a.st.ack_miss + spi_err + b_rx_bad + pat_len_bad;
                atomic_store(&s_msnap_busy, true);
                xTaskNotifyGive(s_mrep_task);
            }
            xfer_max = 0;
        }
    }
}

esp_err_t enc_wire_master_start(const enc_wire_cfg_t *cfg)
{
    if (cfg->channels == 0 || cfg->channels > ENC_LINK_MAX_CHANNELS || cfg->clock_hz == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    s_cfg = *cfg;
    if (xTaskCreate(master_reporter, "enc_wire_mrep", 4096, NULL, REPORTER_PRIO, &s_mrep_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return xTaskCreatePinnedToCore(master_task, "enc_wire_m", 4096, NULL, cfg->priority, &s_master_task, cfg->core) ==
                   pdPASS
               ? ESP_OK
               : ESP_ERR_NO_MEM;
}

/* ---- slave building blocks ---------------------------------------------------------------- */

/*
 * Start-up guard (2026-10-24): the hub kit's S31 images drive GPIO 2/3/4 (I2S1, bus B) and 32 (link B's
 * UART TX). The ESP-IDF SPI slave drives MISO whenever it is set up (not only while CS is low), so the encoder
 * keeps all five pins as inputs (B_READY too: the pull-ups read "not ready") until CS has stayed high and SCLK
 * low for WIRE_QUIET_MS, and gives them back (inputs again) when it sees SCLK move while CS is high.
 */
#define WIRE_QUIET_MS 100

static int s_ready_gpio = -1;

/* The callbacks run in the SPI slave ISR, which is in IRAM (CONFIG_SPI_SLAVE_ISR_IN_IRAM): the inline LL setter,
 * not gpio_set_level() (in flash). With two transactions queued, post_trans (high) is followed at once by the next
 * transaction's post_setup (low). */
static void IRAM_ATTR slave_post_setup(spi_slave_transaction_t *t)
{
    gpio_ll_set_level(&GPIO, s_ready_gpio, 0); /* a transaction is set up and its reply is complete: ready */
}

static void IRAM_ATTR slave_post_trans(spi_slave_transaction_t *t)
{
    gpio_ll_set_level(&GPIO, s_ready_gpio, 1);
}

void enc_wire_slave_pins_input(const enc_wire_cfg_t *c)
{
    const gpio_config_t ic = {
        .pin_bit_mask = (1ull << c->sclk_gpio) | (1ull << c->mosi_gpio) | (1ull << c->miso_gpio) |
                        (1ull << c->cs_gpio) | (1ull << c->ready_gpio),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&ic);
    gpio_set_pull_mode(c->sclk_gpio, GPIO_PULLDOWN_ONLY); /* mode 0: SCLK idles low */
}

/* SCLK seen high while CS stayed high around it: somebody else drives the link's pins. */
bool enc_wire_slave_foreign(const enc_wire_cfg_t *c)
{
    for (int k = 0; k < 64; k++) {
        if (gpio_get_level(c->cs_gpio) == 0) {
            return false; /* a transaction is starting: the hub is there */
        }
        const int sclk = gpio_get_level(c->sclk_gpio);
        if (sclk && gpio_get_level(c->cs_gpio)) {
            return true;
        }
        esp_rom_delay_us(3);
    }
    return false;
}

/* CS high and SCLK low for ms milliseconds (sampled 16 times every ms). */
static bool slave_link_quiet(const enc_wire_cfg_t *c, uint32_t ms)
{
    for (uint32_t m = 0; m < ms; m++) {
        for (int k = 0; k < 16; k++) {
            if (gpio_get_level(c->cs_gpio) == 0 || gpio_get_level(c->sclk_gpio) != 0) {
                return false;
            }
            esp_rom_delay_us(25);
        }
        vTaskDelay(1);
    }
    return true;
}

void enc_wire_slave_wait_quiet(const enc_wire_cfg_t *c, const char *who)
{
    enc_wire_slave_pins_input(c);
    int64_t next_wait_log = esp_timer_get_time() + report_us_of(c);
    while (!slave_link_quiet(c, WIRE_QUIET_MS)) {
        vTaskDelay(pdMS_TO_TICKS(10));
        if (esp_timer_get_time() >= next_wait_log) {
            next_wait_log += report_us_of(c);
            ESP_LOGW(TAG, "%s: pins NOT quiet (CS low or SCLK moving): another image drives the link pins? Waiting, "
                          "pins are inputs",
                     who);
        }
    }
}

esp_err_t enc_wire_slave_arm(const enc_wire_cfg_t *c)
{
    s_ready_gpio = c->ready_gpio;
    const spi_bus_config_t bus = {
        .sclk_io_num = c->sclk_gpio,
        .mosi_io_num = c->mosi_gpio,
        .miso_io_num = c->miso_gpio,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = ENC_LINK_MAX_XFER,
    };
    const spi_slave_interface_config_t sc = {
        .spics_io_num = c->cs_gpio,
        .queue_size = ENC_WIRE_SLAVE_DEPTH + 1,
        .mode = 0,
        .post_setup_cb = slave_post_setup,
        .post_trans_cb = slave_post_trans,
    };
    const gpio_config_t rc = {.pin_bit_mask = 1ull << c->ready_gpio, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&rc);
    gpio_set_level(c->ready_gpio, 1);
    esp_err_t err = spi_slave_initialize(WIRE_HOST, &bus, &sc, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        enc_wire_slave_pins_input(c);
        return err;
    }
    /* No hub on the wires: no noise on SCLK, MOSI and CS (the kit's J9 pulls CS up too). */
    gpio_set_pull_mode(c->sclk_gpio, GPIO_PULLDOWN_ONLY);
    gpio_set_pull_mode(c->mosi_gpio, GPIO_PULLUP_ONLY);
    gpio_set_pull_mode(c->cs_gpio, GPIO_PULLUP_ONLY);
    return ESP_OK;
}

void enc_wire_slave_release(const enc_wire_cfg_t *c)
{
    spi_slave_disable(WIRE_HOST); /* free() drops the queued transactions */
    spi_slave_free(WIRE_HOST);
    enc_wire_slave_pins_input(c);
}

/* ---- the wire test's slave ---------------------------------------------------------------- */

/* Build the reply of a transaction: PATTERN once L is known, IDLE before. */
static void slave_reply(uint8_t *tx, const enc_link_b_t *b, uint16_t boot_id, uint32_t seq, size_t last_len)
{
    enc_link_b2a_hdr_t rh = {
        .type = ENC_B2A_IDLE,
        .state = b->in_session ? ENC_B_STATE_RUNNING : ENC_B_STATE_BOOT,
        .boot_id = boot_id,
        .seq = seq,
        .queue_depth = ENC_WIRE_SLAVE_DEPTH,
    };
    if (last_len) {
        rh.type = ENC_B2A_PATTERN;
        rh.payload_len = (uint16_t)enc_link_payload_room(last_len);
        enc_link_pattern_fill(enc_link_payload(tx), rh.payload_len, ENC_LINK_PATTERN_SEED_B, seq);
    }
    enc_link_b_fill_reply(b, &rh);
    enc_link_b2a_seal(tx, ENC_LINK_MAX_XFER, &rh);
}

typedef struct {
    int64_t t_s;
    uint16_t boot_id, session;
    uint32_t last_len, len_changes, releases;
    enc_link_b_stats_t st;
    uint64_t pat_bytes, pat_bits;
    bool in_session;
} slave_snap_t;

static slave_snap_t s_ssnap;
static atomic_bool s_ssnap_busy;
static TaskHandle_t s_srep_task;

static void slave_reporter(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const slave_snap_t *x = &s_ssnap;
        const enc_link_b_stats_t *s = &x->st;
        const uint64_t errors = (uint64_t)s->rx_bad_total + x->pat_bytes;
        ESP_LOGI(TAG,
                 "ENC_LINK_WIRE slave t=%" PRId64 "s boot=%04x session=%u L=%" PRIu32 " depth=%u blocks_ok=%" PRIu32
                 " bad=%" PRIu32 " (short %" PRIu32 " magic %" PRIu32 " version %" PRIu32 " hdr %" PRIu32
                 " length %" PRIu32 " crc %" PRIu32 " format %" PRIu32 ") pat_bytes=%" PRIu64 " pat_bits=%" PRIu64
                 " gaps=%" PRIu32 " repeats=%" PRIu32 " sessions=%" PRIu32 " restarts=%" PRIu32 " len_changes=%" PRIu32
                 " releases=%" PRIu32 " | errors=%" PRIu64 "%s",
                 x->t_s, x->boot_id, x->in_session ? x->session : 0, x->last_len, (unsigned)ENC_WIRE_SLAVE_DEPTH,
                 s->blocks_ok, s->rx_bad_total, s->rx_bad[ENC_LINK_E_SHORT], s->rx_bad[ENC_LINK_E_MAGIC],
                 s->rx_bad[ENC_LINK_E_VERSION], s->rx_bad[ENC_LINK_E_HDR], s->rx_bad[ENC_LINK_E_LENGTH],
                 s->rx_bad[ENC_LINK_E_CRC], s->rx_bad[ENC_LINK_E_FORMAT], x->pat_bytes, x->pat_bits, s->rx_gaps,
                 s->repeats, s->sessions, s->restarts, x->len_changes, x->releases, errors,
                 errors == 0 && x->in_session ? " CLEAN" : "");
        atomic_store(&s_ssnap_busy, false);
    }
}

static void slave_task(void *arg)
{
    const enc_wire_cfg_t *c = &s_cfg;
    enc_wire_slave_pins_input(c);

    uint8_t *tx[ENC_WIRE_SLAVE_DEPTH], *rx[ENC_WIRE_SLAVE_DEPTH];
    for (int i = 0; i < ENC_WIRE_SLAVE_DEPTH; i++) {
        tx[i] = enc_wire_dma_buf();
        rx[i] = enc_wire_dma_buf();
        if (!tx[i] || !rx[i]) {
            ESP_LOGE(TAG, "ENC_LINK_WIRE slave start FAILED: no DMA memory");
            vTaskDelete(NULL);
            return;
        }
    }
    uint16_t boot_id = (uint16_t)esp_random();
    if (boot_id == 0) {
        boot_id = 1;
    }
    ESP_LOGI(TAG, "ENC_LINK_WIRE slave boot %04x: SPI2 SCLK %d MOSI %d MISO %d CS %d B_READY %d, CRC selftest %s; "
                  "pins stay inputs until CS is high and SCLK low for %d ms; %d transactions queued ahead",
             boot_id, c->sclk_gpio, c->mosi_gpio, c->miso_gpio, c->cs_gpio, c->ready_gpio,
             enc_link_crc32_selftest() ? "ok" : "FAILED", WIRE_QUIET_MS, ENC_WIRE_SLAVE_DEPTH);

    enc_link_b_t b;
    enc_link_b_init(&b);
    uint32_t seq = 0, len_changes = 0, last_len = 0, releases = 0;
    uint64_t pat_bytes = 0, pat_bits = 0;
    const int64_t t_start = esp_timer_get_time();
    int64_t next_report = t_start + report_us();
    spi_slave_transaction_t t[ENC_WIRE_SLAVE_DEPTH];

    for (;;) {
        enc_wire_slave_wait_quiet(c, "ENC_LINK_WIRE slave");
        esp_err_t err = enc_wire_slave_arm(c);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ENC_LINK_WIRE slave start FAILED: %s", esp_err_to_name(err));
            vTaskDelete(NULL);
            return;
        }
        ESP_LOGI(TAG, "ENC_LINK_WIRE slave: link quiet, SPI slave armed (MISO and B_READY driven)");

        /* Two transactions queued: the hardware has one, the driver the next. A finished buffer pair is checked,
         * refilled and queued again at once, behind the one now in the hardware. */
        for (int i = 0; i < ENC_WIRE_SLAVE_DEPTH; i++) {
            memset(tx[i], 0, ENC_LINK_MAX_XFER);
            memset(rx[i], 0, ENC_LINK_MAX_XFER);
            slave_reply(tx[i], &b, boot_id, seq++, last_len);
            t[i] = (spi_slave_transaction_t){.length = ENC_LINK_MAX_XFER * 8, .tx_buffer = tx[i], .rx_buffer = rx[i],
                                             .user = (void *)(intptr_t)i};
            spi_slave_queue_trans(WIRE_HOST, &t[i], portMAX_DELAY);
        }

        bool foreign = false;
        while (!foreign) {
            spi_slave_transaction_t *done = NULL;
            err = spi_slave_get_trans_result(WIRE_HOST, &done, pdMS_TO_TICKS(WIRE_BLOCK_US / 1000));
            if (err == ESP_ERR_TIMEOUT) {
                if (enc_link_b_tick_idle(&b)) {
                    ESP_LOGI(TAG, "ENC_LINK_WIRE slave: the hub is silent, session dropped");
                }
                foreign = enc_wire_slave_foreign(c);
            } else if (done != NULL) {
                const int cur = (int)(intptr_t)done->user;
                const size_t len = done->trans_len / 8;
                enc_link_a2b_hdr_t h = {0};
                const uint8_t *pl = NULL;
                const enc_link_err_t e =
                    (err != ESP_OK || len == 0) ? ENC_LINK_E_SHORT : enc_link_a2b_parse(rx[cur], len, &h, &pl);
                const enc_link_b_action_t act = enc_link_b_rx(&b, e, &h);
                if (e == ENC_LINK_OK) {
                    if (len != last_len) {
                        len_changes++;
                        last_len = (uint32_t)len;
                    }
                    if (act == ENC_B_NEW_SESSION) {
                        ESP_LOGI(TAG, "ENC_LINK_WIRE slave: session %u, %u channels, L %u", h.session, h.channels,
                                 (unsigned)len);
                    }
                    if (h.type == ENC_A2B_PATTERN) {
                        enc_link_pattern_check_t pc;
                        if (enc_link_pattern_check(pl, h.payload_len, ENC_LINK_PATTERN_SEED_A, h.seq, &pc)) {
                            pat_bytes += pc.bad_bytes;
                            pat_bits += pc.bad_bits;
                        }
                    }
                }
                /* This pair again, behind the transaction now in the hardware. */
                slave_reply(tx[cur], &b, boot_id, seq++, last_len);
                t[cur] = (spi_slave_transaction_t){.length = ENC_LINK_MAX_XFER * 8, .tx_buffer = tx[cur],
                                                   .rx_buffer = rx[cur], .user = (void *)(intptr_t)cur};
                spi_slave_queue_trans(WIRE_HOST, &t[cur], portMAX_DELAY);
            }

            const int64_t now = esp_timer_get_time();
            if (now >= next_report) {
                next_report += report_us();
                if (!atomic_load(&s_ssnap_busy)) {
                    s_ssnap = (slave_snap_t){.t_s = (now - t_start) / 1000000,
                                             .boot_id = boot_id,
                                             .session = b.session,
                                             .in_session = b.in_session,
                                             .last_len = last_len,
                                             .len_changes = len_changes,
                                             .releases = releases,
                                             .st = b.st,
                                             .pat_bytes = pat_bytes,
                                             .pat_bits = pat_bits};
                    atomic_store(&s_ssnap_busy, true);
                    xTaskNotifyGive(s_srep_task);
                }
            }
        }
        /* Somebody else drives the pins (e.g. the hub was flashed with an S31 image): give them back. */
        releases++;
        ESP_LOGW(TAG, "ENC_LINK_WIRE slave: SCLK moves while CS is high: another image drives the link pins; "
                      "SPI slave released, pins are inputs again");
        enc_wire_slave_release(c);
        b.in_session = false; /* the counters go on */
        last_len = 0;
    }
}

esp_err_t enc_wire_slave_start(const enc_wire_cfg_t *cfg)
{
    s_cfg = *cfg;
    if (xTaskCreate(slave_reporter, "enc_wire_srep", 4096, NULL, REPORTER_PRIO, &s_srep_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return xTaskCreatePinnedToCore(slave_task, "enc_wire_s", 4096, NULL, cfg->priority, NULL, cfg->core) == pdPASS
               ? ESP_OK
               : ESP_ERR_NO_MEM;
}
