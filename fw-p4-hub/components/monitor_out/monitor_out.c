/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * monitor_out — one raw USB channel or one broadcast to the ES8311 + NS4150B speaker of the
 * Waveshare P4 kit.
 *
 *   audio_hub task (core 0) --raw USB tap / local-output tap: copy 1 channel--> audio_ring
 *        --> playback task (core 1, above the multicast sender: CONFIG_MONITOR_OUT_TASK_PRIORITY)
 *        --> esp_codec_dev (ES8311 over I2C_NUM_0) --> I2S_NUM_2 master (48 kHz, audio_hub's clock)
 *
 * A broadcast comes from audio_hub's local-output tap: the broadcast feed, delayed so the speaker plays
 * at the presentation time T while T is on (ADR-0015; this path's own latency is reported to audio_hub
 * at start, report_latency), sample for sample the feed while T is off. A raw USB channel is never
 * delayed. Both taps run in the audio task, one after the other, and only the one the selection is for
 * copies (monitor_src_feed), so the ring keeps a single producer. The taps never block (a block is
 * dropped when the ring is full). I2S2 runs on the clock audio_hub picked at boot for the S31 buses
 * (APLL or crystal, pick_clock), so producer and consumer run at the same rate and the ring level stays
 * put.
 */
#include "monitor_out.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "es8311_codec.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "audio_hub.h"
#include "audio_ring.h"
#include "monitor_src.h"

static const char *TAG = "monitor_out";

#define RATE           48000
#define BLOCK_FRAMES   MONITOR_SRC_PIECE_FRAMES /* 5 ms, same as the audio hub and one I2S2 descriptor */
#define RING_BYTES     8192                     /* 4096 mono samples = 85 ms */

/* The hub's USB FIFO level after a read (a sample also waits for the 5 ms block read): part of the
 * local path's latency (docs/runbooks/p4-audio-presentation.md). */
#ifdef CONFIG_HUB_USB_TARGET_MS
#define USB_TARGET_MS CONFIG_HUB_USB_TARGET_MS
#else
#define USB_TARGET_MS 8
#endif

static struct {
    audio_ring_t ring;
    monitor_feed_t feed;       /* the taps' side of the ring: no_source, dropped */
    atomic_int sel;            /* packed monitor_src selection, -1 = off */
    atomic_bool ready;
    atomic_bool usb_tap;       /* raw USB tap registered */
    atomic_bool local_tap;     /* local-output tap registered (the broadcasts) */
    atomic_bool waiting;       /* the playback task waits for the start level: wake it on a block */
    atomic_uint underruns;
    atomic_uint late;          /* silent DMA blocks because the playback task was late */
    atomic_int volume;
    atomic_bool volume_changed;
    size_t start_bytes;        /* ring level the playback starts at (monitor_src_start_blocks) */
    TaskHandle_t task;
    i2s_chan_handle_t tx;
    esp_codec_dev_handle_t codec;
} m = {.sel = MONITOR_SRC_PACKED_OFF};

/* Blocks I2S2 started without new data (ESP-IDF's on_send_q_ovf, from the DMA ISR): while nothing plays
 * that is every block; while playing it means the playback task was late (core 1 busy above it). */
static atomic_uint s_dma_silent;

static uint8_t s_ring_mem[RING_BYTES];
static int16_t s_mono[BLOCK_FRAMES];
static int16_t s_stereo[BLOCK_FRAMES * 2];

/* ------------------------------------------------------------------------- */
/* Taps (audio_hub task, core 0): copy the selected channel, never block      */
/* ------------------------------------------------------------------------- */

static void take(monitor_src_kind_t kind, const int16_t *frames, size_t n_frames, uint8_t channels)
{
    if (monitor_src_feed(&m.feed, atomic_load(&m.sel), kind, frames, n_frames, channels) &&
        atomic_load(&m.waiting)) {
        xTaskNotifyGive(m.task); /* start right after the block that reaches the start level */
    }
}

/* The USB input as it arrives: usb_audio_channels() wide (4, or 8 in the 8-channel build). */
static void tap_usb(void *ctx, const int16_t *frames, size_t n_frames, uint8_t channels)
{
    take(MONITOR_SRC_USB, frames, n_frames, channels);
}

/* The four broadcasts as sent to the S31s, channel (board - 'A') * 2 + slot, at T while T is on. */
static void tap_local(void *ctx, const int16_t *frames, size_t n_frames, uint8_t channels)
{
    take(MONITOR_SRC_BROADCAST, frames, n_frames, channels);
}

/* ------------------------------------------------------------------------- */
/* Presentation time (ADR-0015)                                               */
/* ------------------------------------------------------------------------- */

/* How far ahead of the presentation time T a source of this kind plays, in ms (negative: behind it).
 * 0 while T is off. A raw USB channel is never delayed: it plays T minus the path's latency early. */
static int32_t early_ms(monitor_src_kind_t kind)
{
    audio_hub_presentation_t p;
    audio_hub_get_presentation(&p);
    if (p.presentation_ms == 0 || kind == MONITOR_SRC_OFF) {
        return 0;
    }
    if (kind == MONITOR_SRC_USB) {
        int32_t us = (int32_t)p.presentation_ms * 1000 - (int32_t)p.latency_us[AUDIO_HUB_PATH_LOCAL];
        return us >= 0 ? (us + 500) / 1000 : -((500 - us) / 1000);
    }
    return -(int32_t)((p.late_us[AUDIO_HUB_PATH_LOCAL] + 500) / 1000);
}

/* Tell audio_hub this path's own latency, so the local-output tap is delayed by T minus it. From
 * monitor_out_start(), i.e. hub_app's start sequence (audio_hub's control-task rule). */
static void report_latency(void)
{
    const unsigned blocks = monitor_src_start_blocks(CONFIG_MONITOR_OUT_CUSHION_MS);
    const uint32_t us = monitor_src_local_latency_us(CONFIG_MONITOR_OUT_CUSHION_MS, USB_TARGET_MS);
    const uint32_t ring_dma_us = monitor_src_ring_dma_us(blocks);
    esp_err_t err = audio_hub_set_path_latency_us(AUDIO_HUB_PATH_LOCAL, us);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "audio_hub refused the local path's latency %" PRIu32 " us (%s): it keeps its estimate", us,
                 esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "local path latency %" PRIu32 ".%" PRIu32 " ms reported to audio_hub: USB FIFO %u + ring and "
             "I2S2 DMA %" PRIu32 ".%" PRIu32 " (+-2.5, starts at %u blocks) + DAC %u",
             us / 1000, (us % 1000) / 100, (unsigned)USB_TARGET_MS + 5, ring_dma_us / 1000,
             (ring_dma_us % 1000) / 100, blocks, (unsigned)(MONITOR_SRC_DAC_US / 1000));
}

/* ------------------------------------------------------------------------- */
/* Playback task (core 1, low priority)                                       */
/* ------------------------------------------------------------------------- */

static void pa_enable(bool on)
{
#if CONFIG_MONITOR_OUT_PA_GPIO >= 0
    gpio_set_level(CONFIG_MONITOR_OUT_PA_GPIO, on ? 1 : 0); /* NS4150B CTRL, active high */
#else
    (void)on;
#endif
}

static void log_selection(int packed)
{
    monitor_src_t s = monitor_src_unpack(packed);
    if (s.kind == MONITOR_SRC_OFF) {
        ESP_LOGI(TAG, "off");
        return;
    }
    audio_hub_presentation_t p;
    audio_hub_get_presentation(&p);
    if (s.kind == MONITOR_SRC_USB) {
        int32_t early = early_ms(MONITOR_SRC_USB);
        if (p.presentation_ms != 0 && early > 0) {
            ESP_LOGW(TAG, "listening to USB channel %d: not delayed, it plays about %" PRId32 " ms before the "
                     "picture (presentation time %" PRIu32 " ms); a broadcast plays in time", s.index, early,
                     p.presentation_ms);
        } else {
            ESP_LOGI(TAG, "listening to USB channel %d", s.index);
        }
    } else if (s.index < AUDIO_HUB_FEED_CHANNELS) {
        if (p.presentation_ms != 0) {
            ESP_LOGI(TAG, "listening to the broadcast of board %c slot %d (channel %d), at the presentation "
                     "time %" PRIu32 " ms", 'A' + s.index / ROUTER_SIDES, s.index % ROUTER_SIDES, s.index,
                     p.presentation_ms);
        } else {
            ESP_LOGI(TAG, "listening to the broadcast of board %c slot %d (channel %d)",
                     'A' + s.index / ROUTER_SIDES, s.index % ROUTER_SIDES, s.index);
        }
    } else {
        ESP_LOGW(TAG, "no broadcast channel %d (0..%d)", s.index, AUDIO_HUB_FEED_CHANNELS - 1);
    }
}

/* Mono -> both DAC channels. Blocks until a DMA descriptor is free: paces this task at I2S2's rate. */
static void write_block(const int16_t *mono)
{
    for (int i = 0; i < BLOCK_FRAMES; i++) {
        s_stereo[2 * i] = mono[i];
        s_stereo[2 * i + 1] = mono[i];
    }
    esp_codec_dev_write(m.codec, s_stereo, sizeof s_stereo);
}

/* Leaving a source that plays: its next block, faded out, so it does not stop on a click. The taps
 * already copy the new selection, but the oldest block in the ring is still the old source (the ring
 * holds the cushion when a write returns). Then the ring is flushed. */
static void fade_out(void)
{
    if (audio_ring_read_all(&m.ring, s_mono, sizeof s_mono)) {
        monitor_src_ramp(s_mono, BLOCK_FRAMES, false);
        write_block(s_mono);
    }
}

static void playback_task(void *arg)
{
    int playing = MONITOR_SRC_PACKED_OFF;
    bool started = false; /* the ring reached the start level and feeds the DMA */
    bool fade_in = false;
    bool watch_dma = false;   /* s_dma_silent counts our lateness from the next write on */
    uint32_t silent_seen = 0; /* s_dma_silent at the last look */

    for (;;) {
        int sel = atomic_load(&m.sel);
        if (atomic_exchange(&m.volume_changed, false)) {
            esp_codec_dev_set_out_vol(m.codec, atomic_load(&m.volume));
        }
        if (sel != playing) {
            if (started) {
                fade_out();
                if (sel < 0) {
                    /* Let the DMA play the faded block before the DAC mutes and the PA goes off. */
                    vTaskDelay(pdMS_TO_TICKS((MONITOR_SRC_DMA_DESC + 1) * MONITOR_SRC_BLOCK_US / 1000));
                }
            }
            /* Start clean (consumer-side flush is SPSC-safe). */
            audio_ring_flush(&m.ring);
            started = false;
            playing = sel;
            esp_codec_dev_set_out_mute(m.codec, sel < 0);
            pa_enable(sel >= 0);
            log_selection(sel);
        }
        if (sel < 0) {
            /* Nothing to play: the I2S channel keeps sending zeros (auto_clear). */
            atomic_store(&m.waiting, false);
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (!started) {
            /* Wait for the start level (monitor_src_start_blocks): the tap wakes us on each block, so the
             * playback starts right after the block that reaches it and the latency is the one reported. The
             * DMA is idle by now (it held at most 20 ms when the ring was flushed or ran dry). */
            atomic_store(&m.waiting, true);
            if (audio_ring_level(&m.ring) < m.start_bytes) {
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
                continue;
            }
            atomic_store(&m.waiting, false);
            started = true;
            fade_in = true;
            watch_dma = false;
        }
        if (!audio_ring_read_all(&m.ring, s_mono, sizeof s_mono)) {
            /* Ran dry (the cut cannot be faded: nothing is left). The DMA plays out what it has, then
             * zeros (auto_clear); the playback starts again at the start level, with a fade in. */
            atomic_fetch_add(&m.underruns, 1);
            started = false;
            continue;
        }
        if (fade_in) {
            monitor_src_ramp(s_mono, BLOCK_FRAMES, true);
            fade_in = false;
        }
        write_block(s_mono);
        /* Was the DMA left without data since the last look (docs/monitor-out.md "Clicks")? Counted from
         * the first write after a start: until then the idle DMA plays zeros by design, and once that write
         * has taken a descriptor, another silent block needs three more descriptor ends without us. */
        const uint32_t silent = atomic_load(&s_dma_silent);
        if (!watch_dma) {
            watch_dma = true;
        } else if (silent != silent_seen) {
            /* Each silent block delays everything after it by one block: skip as many from the ring, so
             * the latency is the reported one again, and fade in after the gap. Counted here, logged by
             * log_task (never from this loop). */
            atomic_fetch_add(&m.late, silent - silent_seen);
            monitor_src_skip_late(&m.ring, silent - silent_seen);
            fade_in = true;
        }
        silent_seen = silent;
    }
}

/* ------------------------------------------------------------------------- */
/* The 5 s counter line (priority 1, core 1): only when a counter moved       */
/* ------------------------------------------------------------------------- */

#define LOG_PERIOD_MS 5000

static void log_task(void *arg)
{
    uint32_t late = 0, underruns = 0, dropped = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(LOG_PERIOD_MS));
        const uint32_t l = atomic_load(&m.late);
        const uint32_t u = atomic_load(&m.underruns);
        const uint32_t d = atomic_load(&m.feed.dropped);
        if (l == late && u == underruns && d == dropped) {
            continue;
        }
        const monitor_src_t s = monitor_src_unpack(atomic_load(&m.sel));
        const char *what = s.kind == MONITOR_SRC_USB ? "USB channel" : s.kind == MONITOR_SRC_BROADCAST ? "broadcast channel"
                                                                                                         : "off";
        const unsigned ring_ms = (unsigned)(audio_ring_level(&m.ring) / sizeof(int16_t) / (RATE / 1000));
        ESP_LOGW(TAG, "over %d s: late %" PRIu32 " (+%" PRIu32 " silent 5 ms blocks, playback task behind), underruns "
                 "%" PRIu32 " (+%" PRIu32 ", ring ran dry), dropped %" PRIu32 " (+%" PRIu32 ", ring full); ring %u ms; "
                 "%s %d", LOG_PERIOD_MS / 1000, l, l - late, u, u - underruns, d, d - dropped, ring_ms, what, s.index);
        late = l;
        underruns = u;
        dropped = d;
    }
}

/* ------------------------------------------------------------------------- */
/* Setup                                                                      */
/* ------------------------------------------------------------------------- */

/* I2C_NUM_0 (GPIO7/8) is shared with the touch controller and the backlight MCU. Rule for every
 * user: take the existing bus, create it only if nobody has (docs/monitor-out.md). */
static esp_err_t get_i2c_bus(i2c_master_bus_handle_t *bus)
{
    /* The lookup logs an error when the port is still free, the normal case on a kit without the
     * display (it does not keep its bus): silence it, as hub_ui's ui_display.c does. */
    esp_log_level_t lvl = esp_log_level_get("i2c.master");
    esp_log_level_set("i2c.master", ESP_LOG_NONE);
    esp_err_t found = i2c_master_get_bus_handle(CONFIG_MONITOR_OUT_I2C_PORT, bus);
    esp_log_level_set("i2c.master", lvl);
    if (found == ESP_OK && *bus != NULL) {
        return ESP_OK;
    }
    i2c_master_bus_config_t cfg = {
        .i2c_port = CONFIG_MONITOR_OUT_I2C_PORT,
        .sda_io_num = CONFIG_MONITOR_OUT_I2C_SDA_GPIO,
        .scl_io_num = CONFIG_MONITOR_OUT_I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    return i2c_new_master_bus(&cfg, bus);
}

/* I2S2 runs on the clock audio_hub picked at boot (audio_hub_stats_t.clk, docs/runbooks/
 * p4-audio-clock.md), so the taps (paced by audio_hub's clock) and this playback (paced by I2S2) run at
 * the same rate and the ring level stays put. On another clock the two drift apart: at the -18750 ppm
 * bench L1 measured on the v1.3 kit's APLL, the ring would drop or repeat a 5 ms block every ~0.27 s.
 * The same source and MCLK multiple as the S31 buses; on the APLL the driver finds it held by them and
 * keeps its frequency (a warning "APLL is occupied already ..." with equal frequencies is expected). */
typedef struct {
    i2s_clock_src_t src;
    i2s_mclk_multiple_t mclk_multiple;
    const char *name;
} mon_clk_t;

static const mon_clk_t s_clk[AUDIO_HUB_CLK_COUNT] = {
    /* audio_hub not started: nothing to follow (nothing plays either); the crystal is exact. */
    [AUDIO_HUB_CLK_NONE] = {I2S_CLK_SRC_XTAL, I2S_MCLK_MULTIPLE_256, "XTAL 256 fs"},
    /* MCLK 12.288 MHz = APLL 24.576 MHz / 2 */
    [AUDIO_HUB_CLK_APLL] = {I2S_CLK_SRC_APLL, I2S_MCLK_MULTIPLE_256, "APLL 256 fs"},
    /* MCLK 12.288 MHz = 40 MHz / (3 + 49/192): edges move by up to 25 ns (see docs/monitor-out.md) */
    [AUDIO_HUB_CLK_XTAL] = {I2S_CLK_SRC_XTAL, I2S_MCLK_MULTIPLE_256, "XTAL 256 fs"},
    /* MCLK 18.432 MHz = APLL 36.864 MHz / 2: the divider chain the probe accepted for the buses */
    [AUDIO_HUB_CLK_APLL_384] = {I2S_CLK_SRC_APLL, I2S_MCLK_MULTIPLE_384, "APLL 384 fs"},
};

static const mon_clk_t *s_mon_clk = &s_clk[AUDIO_HUB_CLK_APLL];

static void pick_clock(void)
{
    audio_hub_stats_t st;
    audio_hub_get_stats(&st);
    int clk = (int)st.clk;
    if (clk <= AUDIO_HUB_CLK_NONE || clk >= AUDIO_HUB_CLK_COUNT) {
        ESP_LOGW(TAG, "audio_hub has no clock yet (start monitor_out after audio_hub_start): using %s",
                 s_clk[AUDIO_HUB_CLK_NONE].name);
        clk = AUDIO_HUB_CLK_NONE;
    }
    s_mon_clk = &s_clk[clk];
}

/* DMA ISR: a descriptor starts that nobody refilled (it plays zeros, auto_clear). Counted only. */
static IRAM_ATTR bool on_dma_silent(i2s_chan_handle_t handle, i2s_event_data_t *event, void *ctx)
{
    atomic_fetch_add_explicit(&s_dma_silent, 1, memory_order_relaxed);
    return false;
}

static esp_err_t i2s_init(void)
{
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(CONFIG_MONITOR_OUT_I2S_PORT, I2S_ROLE_MASTER);
    cc.dma_desc_num = 4;
    cc.dma_frame_num = BLOCK_FRAMES;
    cc.auto_clear = true; /* zeros when we stop feeding it */
    esp_err_t err = i2s_new_channel(&cc, &m.tx, NULL);
    if (err) {
        return err;
    }
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = CONFIG_MONITOR_OUT_I2S_MCLK_GPIO,
            .bclk = CONFIG_MONITOR_OUT_I2S_BCLK_GPIO,
            .ws = CONFIG_MONITOR_OUT_I2S_WS_GPIO,
            .dout = CONFIG_MONITOR_OUT_I2S_DOUT_GPIO,
            .din = I2S_GPIO_UNUSED,
        },
    };
    sc.clk_cfg.clk_src = s_mon_clk->src;
    sc.clk_cfg.mclk_multiple = s_mon_clk->mclk_multiple;
    err = i2s_channel_init_std_mode(m.tx, &sc);
    if (err) {
        return err;
    }
    /* Before the enable: the driver refuses DMA callbacks on a running channel. */
    const i2s_event_callbacks_t cbs = {.on_send_q_ovf = on_dma_silent};
    err = i2s_channel_register_event_callback(m.tx, &cbs, NULL);
    if (err) {
        return err;
    }
    /* Enabled now (sending zeros, PA off): esp_codec_dev_open() disables the channel before it
     * reconfigures the clock and enables it again; on a channel that never ran, that disable logs
     * "E i2s_common: ... the channel has not been enabled yet" (harmless, but reads as a fault). */
    return i2s_channel_enable(m.tx);
}

static esp_err_t codec_init(i2c_master_bus_handle_t bus)
{
    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = CONFIG_MONITOR_OUT_I2S_PORT,
        .rx_handle = NULL,
        .tx_handle = m.tx,
        .clk_src = s_mon_clk->src, /* esp_codec_dev reconfigures the clock on open: keep ours */
    };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = CONFIG_MONITOR_OUT_I2C_PORT,
        .addr = ES8311_CODEC_DEFAULT_ADDR, /* 8-bit 0x30 = 7-bit 0x18 (CE low) */
        .bus_handle = bus,
    };
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    if (data_if == NULL || ctrl_if == NULL || gpio_if == NULL) {
        return ESP_ERR_NO_MEM;
    }

    es8311_codec_cfg_t es_cfg = {
        .ctrl_if = ctrl_if,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = -1, /* we switch the PA ourselves: off whenever nothing is selected */
        .pa_reverted = false,
        .master_mode = false,
        .use_mclk = true,
        .hw_gain = {.pa_voltage = 5.0f, .codec_dac_voltage = 3.3f},
        .mclk_div = (uint16_t)s_mon_clk->mclk_multiple, /* MCLK / fs: 256, or 384 on APLL 384 fs */
    };
    const audio_codec_if_t *codec_if = es8311_codec_new(&es_cfg);
    if (codec_if == NULL) {
        return ESP_ERR_NOT_FOUND; /* no ACK from the ES8311 */
    }
    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = codec_if,
        .data_if = data_if,
    };
    m.codec = esp_codec_dev_new(&dev_cfg);
    if (m.codec == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_codec_dev_set_out_vol(m.codec, atomic_load(&m.volume));
    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel = 2,
        .sample_rate = RATE,
        .mclk_multiple = (int)s_mon_clk->mclk_multiple,
    };
    if (esp_codec_dev_open(m.codec, &fs) != ESP_CODEC_DEV_OK) {
        return ESP_FAIL;
    }
    esp_codec_dev_set_out_mute(m.codec, true);
    return ESP_OK;
}

esp_err_t monitor_out_start(void)
{
    if (atomic_load(&m.ready)) {
        return ESP_OK;
    }
    atomic_store(&m.volume, CONFIG_MONITOR_OUT_VOLUME);
    audio_ring_init(&m.ring, s_ring_mem, sizeof s_ring_mem);
    m.feed.ring = &m.ring;
    m.start_bytes = monitor_src_start_blocks(CONFIG_MONITOR_OUT_CUSHION_MS) * BLOCK_FRAMES * sizeof(int16_t);

#if CONFIG_MONITOR_OUT_PA_GPIO >= 0
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_MONITOR_OUT_PA_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    pa_enable(false);
#endif

    pick_clock();
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t err = get_i2c_bus(&bus);
    if (err == ESP_OK) {
        err = i2s_init();
    }
    if (err == ESP_OK) {
        err = codec_init(bus);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ES8311 monitor output not available: %s", esp_err_to_name(err));
        if (m.tx != NULL) {
            /* No codec: stop the clocks on the ES8311 pins and free I2S2. The disable fails
             * harmlessly when i2s_init() stopped before enabling. */
            esp_log_level_t lvl = esp_log_level_get("i2s_common");
            esp_log_level_set("i2s_common", ESP_LOG_NONE);
            i2s_channel_disable(m.tx);
            esp_log_level_set("i2s_common", lvl);
            i2s_del_channel(m.tx);
            m.tx = NULL;
        }
        return err;
    }
    if (xTaskCreatePinnedToCore(playback_task, "mon_out", 4096, NULL, CONFIG_MONITOR_OUT_TASK_PRIORITY, &m.task,
                                1) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCore(log_task, "mon_log", 3072, NULL, 1, NULL, 1) != pdPASS) {
        ESP_LOGW(TAG, "no memory for the 5 s counter line (the counters are still in monitor_out_get_stats)");
    }
    /* Before the local-output tap delivers: audio_hub then delays it by T minus this path's latency. */
    report_latency();
    /* One slot of each kind (AUDIO_HUB_MAX_TAPS, AUDIO_HUB_MAX_LOCAL_TAPS); either alone is useful. The
     * broadcasts come from the local-output tap, not the broadcast feed, so they follow T (ADR-0015). */
    atomic_store(&m.usb_tap, audio_hub_add_tap(tap_usb, NULL));
    if (atomic_load(&m.usb_tap)) {
        /* Idle while no USB channel is selected: audio_hub then skips its 16-bit copy of the input (tap-idle). */
        audio_hub_tap_set_idle(tap_usb, monitor_src_usb_tap_idle(atomic_load(&m.sel)));
    }
    atomic_store(&m.local_tap, audio_hub_add_local_tap(tap_local, NULL));
    if (!atomic_load(&m.usb_tap) && !atomic_load(&m.local_tap)) {
        ESP_LOGW(TAG, "no free audio tap");
        return ESP_ERR_NO_MEM;
    }
    if (!atomic_load(&m.usb_tap)) {
        ESP_LOGW(TAG, "no free raw USB tap: only the broadcasts can be heard");
    }
    if (!atomic_load(&m.local_tap)) {
        ESP_LOGW(TAG, "no free local-output tap: only raw USB channels can be heard");
    }
    atomic_store(&m.ready, true);
    ESP_LOGI(TAG, "ready (ES8311 on I2S%d, 48 kHz on %s, audio_hub's clock); select a USB channel or a "
             "broadcast to listen", CONFIG_MONITOR_OUT_I2S_PORT, s_mon_clk->name);
    return ESP_OK;
}

/* The taps keep no_source up to date; a kind without a tap never plays, so flag it here. */
static void select_packed(int packed)
{
    monitor_src_t s = monitor_src_unpack(packed);
    bool tap = s.kind == MONITOR_SRC_USB         ? atomic_load(&m.usb_tap)
               : s.kind == MONITOR_SRC_BROADCAST ? atomic_load(&m.local_tap)
                                                 : true;
    atomic_store(&m.sel, packed);
    atomic_store(&m.feed.no_source, !tap);
    /* After sel: the tap is busy from audio_hub's next block, when the selection already names it; going idle, a
     * last block it still gets is ignored by monitor_src_feed (the selection is no longer USB). */
    if (atomic_load(&m.usb_tap)) {
        audio_hub_tap_set_idle(tap_usb, monitor_src_usb_tap_idle(packed));
    }
}

void monitor_out_select(int usb_channel)
{
    select_packed(monitor_src_pack(MONITOR_SRC_USB, usb_channel));
}

void monitor_out_select_broadcast(int feed_channel)
{
    select_packed(monitor_src_pack(MONITOR_SRC_BROADCAST, feed_channel));
}

int monitor_out_selected(void)
{
    monitor_src_t s = monitor_src_unpack(atomic_load(&m.sel));
    return s.kind == MONITOR_SRC_USB ? s.index : -1;
}

int monitor_out_selected_broadcast(void)
{
    monitor_src_t s = monitor_src_unpack(atomic_load(&m.sel));
    return s.kind == MONITOR_SRC_BROADCAST ? s.index : -1;
}

void monitor_out_set_volume(int volume)
{
    atomic_store(&m.volume, volume < 0 ? 0 : volume > 100 ? 100 : volume);
    atomic_store(&m.volume_changed, true);
}

void monitor_out_get_stats(monitor_out_stats_t *out)
{
    monitor_src_t s = monitor_src_unpack(atomic_load(&m.sel));
    out->ready = atomic_load(&m.ready);
    out->channel = s.kind == MONITOR_SRC_USB ? s.index : -1;
    out->dropped = atomic_load(&m.feed.dropped);
    out->underruns = atomic_load(&m.underruns);
    out->late = atomic_load(&m.late);
    out->broadcast = s.kind == MONITOR_SRC_BROADCAST ? s.index : -1;
    out->no_source = atomic_load(&m.feed.no_source);
    out->volume = atomic_load(&m.volume);
    audio_hub_presentation_t p;
    audio_hub_get_presentation(&p);
    out->latency_us = p.latency_us[AUDIO_HUB_PATH_LOCAL];
    out->latency_reported = p.latency_set[AUDIO_HUB_PATH_LOCAL];
    out->presentation_ms = p.presentation_ms;
    out->early_ms = early_ms(s.kind);
}
