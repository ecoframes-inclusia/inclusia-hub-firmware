/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_audio — I2S input, drift correction, 48→24 kHz, LC3 encoding (see tx_audio.h and ADR-0004).
 *
 * Real-time rules (study p.31-32): everything allocated here at init, audio buffers in internal
 * RAM, no locks between the audio tasks (SPSC rings only), encoder pinned to the SIMD core.
 */
#include "tx_audio.h"

#include <string.h>

#include "sdkconfig.h"
#include "driver/i2s_std.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_asrc.h"
#include "esp_lc3_enc.h"

#include "audio_ring.h"
#include "bcast.h"
#include "drift.h"
#include "dsp_tone.h"
#include "link_proto.h"
#include "tx_bench.h"
#include "tx_tdmin.h"

static const char *TAG = "tx_audio";

/* tx_app hands these values to and from the control link unchanged. */
_Static_assert(TX_INPUT_I2S == (int)LINK_INPUT_I2S && TX_INPUT_TONE == (int)LINK_INPUT_TONE &&
                   TX_INPUT_SILENCE == (int)LINK_INPUT_SILENCE,
               "tx_input_t mirrors link_input_source_t");
_Static_assert(TX_IN_NO_CLOCK == (int)LINK_IN_NO_CLOCK && TX_IN_LOCKING == (int)LINK_IN_LOCKING &&
                   TX_IN_LOCKED == (int)LINK_IN_LOCKED,
               "tx_input_state_t mirrors link_input_state_t");
_Static_assert(TX_AUDIO_MAX_SLOTS <= BCAST_MAX_SLOTS && TX_AUDIO_MAX_ENCODERS >= BCAST_MAX_SLOTS,
               "tx_audio's slot arrays cover the broadcast's slots");

#if CONFIG_AURACAST_TX_TDM_IN
#define TDM_BUILD 1
#else
#define TDM_BUILD 0
#endif

#define IN_RATE          48000
#define IN_CH            2
#define FRAME_BYTES      (IN_CH * sizeof(int16_t))
#define TICK_IN_FRAMES   480      /* 10 ms at 48 kHz */
#define TICK_OUT_FRAMES  240      /* 10 ms at 24 kHz */
#define DMA_CHUNK_FRAMES 240      /* 5 ms per DMA buffer */
#define RING_BYTES       16384    /* 4096 stereo frames = 85 ms */
#define LOCK_CHUNKS      20       /* 100 ms of clean input before "locked" */
#define QUEUE_TARGET     2        /* LC3 frames kept in flight per slot (study p.32: 1-2) */
#define IDENT_LEVEL_DBFS (-12.0f)

static struct {
    tx_audio_cfg_t cfg;
    bool ready; /* tx_audio_init() done: the production path or the bench (CONFIG_AURACAST_TX_BENCH) */
    i2s_chan_handle_t rx;
    audio_ring_t ring;
    /* 32-bit so the write (core 0) and read (core 1) are atomic; wraps every 71 min, differences
     * are taken in uint32 arithmetic. */
    volatile uint32_t last_chunk_us;
    volatile tx_input_t input;
    volatile tx_input_state_t in_state;
    uint32_t lock_chunks;

    drift_ctrl_t drift;
    drift_stretch_t stretch;
    esp_asrc_handle_t asrc;
    void *lc3[TX_AUDIO_MAX_SLOTS];
    dsp_idtone_t ident[TX_AUDIO_MAX_SLOTS];
    TaskHandle_t enc_task;
    TaskHandle_t rx_task;

    /* statistics (written by the audio tasks, read by the app) */
    uint32_t i2s_overruns;
    uint32_t underruns;
    uint32_t frames_encoded;
    uint32_t queue_full;
    uint32_t enc_err;
    uint64_t enc_us_sum;
    uint32_t enc_ticks;
    uint32_t enc_us_max;
    uint32_t enc_us_avg;
} a;

/* Audio buffers: static, internal RAM. */
static uint8_t s_ring_mem[RING_BYTES];
static int16_t s_rx_chunk[DMA_CHUNK_FRAMES * IN_CH];
static int16_t s_in[(TICK_IN_FRAMES + 2) * IN_CH];
static int16_t s_stretched[TICK_IN_FRAMES * IN_CH];
static int16_t s_out24[(TICK_OUT_FRAMES + 16) * IN_CH];
static int16_t s_mono[TX_AUDIO_MAX_SLOTS][TICK_OUT_FRAMES];
static uint8_t s_lc3_out[BCAST_MAX_SDU + 16];

/* ------------------------------------------------------------------------- */
/* I2S slave receiver (core 0, high priority)                                 */
/* ------------------------------------------------------------------------- */

static void rx_task(void *arg)
{
    esp_task_wdt_add(NULL);
    for (;;) {
        size_t got = 0;
        esp_err_t err = i2s_channel_read(a.rx, s_rx_chunk, sizeof s_rx_chunk, &got, 20);
        esp_task_wdt_reset();
        if (err == ESP_OK && got == sizeof s_rx_chunk) {
            a.last_chunk_us = (uint32_t)esp_timer_get_time();
            if (a.lock_chunks < LOCK_CHUNKS) {
                a.lock_chunks++;
                a.in_state = TX_IN_LOCKING;
            } else {
                a.in_state = TX_IN_LOCKED;
            }
            if (a.input == TX_INPUT_I2S && !audio_ring_write_all(&a.ring, s_rx_chunk, got)) {
                a.i2s_overruns++;
            }
        } else if (err == ESP_ERR_TIMEOUT) {
            /* No BCLK from the P4 (unplugged or resetting): the encoder sends silence. */
            a.lock_chunks = 0;
            a.in_state = TX_IN_NO_CLOCK;
        }
    }
}

static esp_err_t i2s_rx_init(void)
{
    /* I2S1: I2S0 carries the (Classic BT) I2S_DESTINATION_BT path; keep it free. */
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_SLAVE);
    cc.dma_desc_num = 6;
    cc.dma_frame_num = DMA_CHUNK_FRAMES;
    esp_err_t err = i2s_new_channel(&cc, NULL, &a.rx);
    if (err) {
        return err;
    }
    /* Link format (docs/hardware/wiring.md): Philips I2S, 48 kHz, 16-bit slots, BCLK 1.536 MHz.
     * 32-bit slots (BCLK 3.072 MHz) would need the APLL as slave source clock on the S31. */
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(IN_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = a.cfg.i2s_bclk_gpio,
            .ws = a.cfg.i2s_ws_gpio,
            .dout = I2S_GPIO_UNUSED,
            .din = a.cfg.i2s_din_gpio,
        },
    };
    err = i2s_channel_init_std_mode(a.rx, &sc);
    if (err == ESP_OK) {
        err = i2s_channel_enable(a.rx);
    }
    return err;
}

/* ------------------------------------------------------------------------- */
/* Encoder (SIMD core), paced by the Bluetooth tick                           */
/* ------------------------------------------------------------------------- */

static void input_i2s_to_mono(void)
{
    uint32_t ring_frames = (uint32_t)(audio_ring_level(&a.ring) / FRAME_BYTES);
    uint32_t since = (uint32_t)esp_timer_get_time() - a.last_chunk_us;
    uint32_t us_since_chunk = (a.in_state == TX_IN_LOCKED && since < 1000000u) ? since : 0;

    drift_decision_t d = drift_tick(&a.drift, ring_frames, us_since_chunk);
    if (d.skip_frames) {
        audio_ring_skip(&a.ring, d.skip_frames * FRAME_BYTES);
    }
    if (d.event == DRIFT_EVT_UNDERFLOW) {
        a.underruns++;
    }
    if (d.read_frames > 0 && audio_ring_read_all(&a.ring, s_in, d.read_frames * FRAME_BYTES)) {
        drift_stretch_s16(&a.stretch, s_in, d.read_frames, s_stretched, TICK_IN_FRAMES);
    } else {
        drift_stretch_silence_s16(&a.stretch, s_stretched, TICK_IN_FRAMES);
    }

    uint32_t out_n = TICK_OUT_FRAMES + 16;
    if (esp_asrc_process(a.asrc, (uint8_t *)s_stretched, TICK_IN_FRAMES, (uint8_t *)s_out24, &out_n) !=
        ESP_ASRC_ERR_OK) {
        out_n = 0;
    }
    if (out_n < TICK_OUT_FRAMES) {
        memset(&s_out24[out_n * IN_CH], 0, (TICK_OUT_FRAMES - out_n) * FRAME_BYTES);
    }
    for (uint8_t s = 0; s < a.cfg.slot_count; s++) {
        const int16_t *src = &s_out24[a.cfg.slot_channel[s] & 1];
        for (int i = 0; i < TICK_OUT_FRAMES; i++) {
            s_mono[s][i] = src[i * IN_CH];
        }
    }
}

static void produce_frame(void)
{
    switch (a.input) {
        case TX_INPUT_TONE:
            for (uint8_t s = 0; s < a.cfg.slot_count; s++) {
                dsp_idtone_fill_s16(&a.ident[s], s_mono[s], TICK_OUT_FRAMES, 1);
            }
            break;
        case TX_INPUT_SILENCE:
            memset(s_mono, 0, sizeof s_mono);
            break;
        case TX_INPUT_I2S:
        default:
            input_i2s_to_mono();
            break;
    }

    for (uint8_t s = 0; s < a.cfg.slot_count; s++) {
        esp_audio_enc_in_frame_t in = {.buffer = (uint8_t *)s_mono[s], .len = sizeof s_mono[s]};
        esp_audio_enc_out_frame_t out = {.buffer = s_lc3_out, .len = sizeof s_lc3_out};
        if (esp_lc3_enc_process(a.lc3[s], &in, &out) != ESP_AUDIO_ERR_OK || out.encoded_bytes != a.cfg.sdu_octets) {
            a.enc_err++;
            continue;
        }
        if (bcast_push_frame(s, s_lc3_out, a.cfg.sdu_octets)) {
            a.frames_encoded++;
        } else {
            a.queue_full++;
        }
    }
}

static bool frames_needed(void)
{
    for (uint8_t s = 0; s < a.cfg.slot_count; s++) {
        if (bcast_queued_frames(s) < QUEUE_TARGET) {
            return true;
        }
    }
    return false;
}

static void enc_task(void *arg)
{
    esp_task_wdt_add(NULL);
    for (;;) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
        esp_task_wdt_reset();

        int64_t t0 = esp_timer_get_time();
        int produced = 0;
        while (produced < QUEUE_TARGET + 1 && frames_needed()) {
            produce_frame();
            produced++;
        }
        if (produced) {
            uint32_t us = (uint32_t)(esp_timer_get_time() - t0) / (uint32_t)produced;
            a.enc_us_sum += us;
            a.enc_ticks++;
            if (us > a.enc_us_max) {
                a.enc_us_max = us;
            }
            if (a.enc_ticks >= 100) {
                a.enc_us_avg = (uint32_t)(a.enc_us_sum / a.enc_ticks);
                a.enc_us_sum = 0;
                a.enc_ticks = 0;
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */

/* An LC3 encoder at the broadcast's rate and frame; *in_bytes = its input frame (16-bit mono). */
static esp_err_t lc3_open_any(void **h, int *in_bytes)
{
    esp_lc3_enc_config_t c = ESP_LC3_ENC_CONFIG_DEFAULT();
    c.sample_rate = a.cfg.out_rate_hz;
    c.bits_per_sample = 16;
    c.channel = 1;
    c.frame_dms = (uint8_t)(a.cfg.frame_us / 100);
    c.nbyte = a.cfg.sdu_octets;
    c.len_prefixed = 0;
    if (esp_lc3_enc_open(&c, sizeof c, h) != ESP_AUDIO_ERR_OK) {
        return ESP_FAIL;
    }
    int out_sz = 0;
    *in_bytes = 0;
    esp_lc3_enc_get_frame_size(*h, in_bytes, &out_sz);
    return ESP_OK;
}

static esp_err_t lc3_open(void **h)
{
    int in_sz = 0;
    esp_err_t err = lc3_open_any(h, &in_sz);
    if (err) {
        return err;
    }
    if (in_sz != (int)sizeof s_mono[0]) {
        ESP_LOGE(TAG, "LC3 input frame %d bytes, expected %u", in_sz, (unsigned)sizeof s_mono[0]);
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

esp_err_t tx_audio_init(const tx_audio_cfg_t *cfg)
{
#if CONFIG_AURACAST_TX_BENCH || CONFIG_AURACAST_TX_TDM_IN
    /* The bench and the TDM input encode at 24 kHz (half-band) or 48 kHz (as received; s31-bcast's
     * AURACAST_TX_PRESET 48_2/4/6); their tick is 10 ms, so no 7.5 ms preset. */
    const bool rate_ok = (cfg != NULL) && (cfg->out_rate_hz == 24000 || cfg->out_rate_hz == 48000);
#else
    const bool rate_ok = (cfg != NULL) && cfg->out_rate_hz == 24000;
#endif
    if (cfg == NULL || cfg->slot_count == 0 || cfg->slot_count > TX_AUDIO_MAX_SLOTS || !rate_ok ||
        cfg->frame_us != 10000 || cfg->sdu_octets > BCAST_MAX_SDU || cfg->in_mode > TX_IN_MODE_TDM4) {
        return ESP_ERR_INVALID_ARG;
    }
    /* One input path per build (tx_audio.h): the caller may name it, not pick the other one. */
    if (cfg->in_mode == (TDM_BUILD ? TX_IN_MODE_I2S_STEREO : TX_IN_MODE_TDM4)) {
        ESP_LOGE(TAG, "input mode %u: this build has the %s input only", cfg->in_mode, TDM_BUILD ? "TDM" : "I2S stereo");
        return ESP_ERR_NOT_SUPPORTED;
    }
    memset(&a, 0, sizeof a);
    a.cfg = *cfg;
#if CONFIG_AURACAST_TX_BENCH
    /* Bench image: tx_bench.c owns the audio path; silence frames still come from here. */
    esp_err_t berr = tx_bench_start(cfg);
    a.ready = berr == ESP_OK;
    return berr;
#endif
#if CONFIG_AURACAST_TX_TDM_IN
    /* TDM show input: tx_tdmin.c owns the audio path; silence frames for tx_app still come from here. */
    a.input = cfg->input;
    esp_err_t terr = tx_tdmin_start(cfg);
    a.ready = terr == ESP_OK;
    return terr;
#endif
    a.input = cfg->input;
    a.in_state = TX_IN_NO_CLOCK;
    audio_ring_init(&a.ring, s_ring_mem, sizeof s_ring_mem);

    drift_cfg_t dc;
    drift_default_cfg(&dc, IN_RATE, TICK_IN_FRAMES, DMA_CHUNK_FRAMES);
    if (!drift_init(&a.drift, &dc) || !drift_stretch_init(&a.stretch, IN_CH)) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_asrc_cfg_t rc = {
        .src_info = {.sample_rate = IN_RATE, .channel = IN_CH, .bits_per_sample = 16},
        .dest_info = {.sample_rate = cfg->out_rate_hz, .channel = IN_CH, .bits_per_sample = 16},
        .weight = NULL,
        .weight_len = 0,
#if CONFIG_AURACAST_ASRC_HW_ONLY
        .perf_type = ESP_ASRC_PERF_TYPE_HW_ONLY,
#else
        .perf_type = ESP_ASRC_PERF_TYPE_AUTO,
#endif
        .complexity = 3,
        .timeout_ms = 5,
    };
    if (esp_asrc_open(&rc, &a.asrc) != ESP_ASRC_ERR_OK) {
        ESP_LOGE(TAG, "ASRC 48->24 kHz open failed");
        return ESP_FAIL;
    }

    for (uint8_t s = 0; s < cfg->slot_count; s++) {
        esp_err_t err = lc3_open(&a.lc3[s]);
        if (err) {
            ESP_LOGE(TAG, "LC3 encoder %u open failed", s);
            return err;
        }
        uint8_t id = cfg->slot_ident[s] ? cfg->slot_ident[s] - 1 : s;
        dsp_idtone_init(&a.ident[s], id, IDENT_LEVEL_DBFS, cfg->out_rate_hz);
    }

    esp_err_t err = i2s_rx_init();
    if (err) {
        ESP_LOGE(TAG, "I2S slave RX init failed: %s", esp_err_to_name(err));
        return err;
    }

    if (xTaskCreatePinnedToCore(rx_task, "i2s_rx", 3072, NULL, 22, &a.rx_task, 0) != pdPASS ||
        xTaskCreatePinnedToCore(enc_task, "enc", 8192, NULL, 20, &a.enc_task, cfg->encoder_core) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "%u slot(s), LC3 %u Hz / %u B, input %d, encoder on core %d", cfg->slot_count,
             (unsigned)cfg->out_rate_hz, cfg->sdu_octets, (int)cfg->input, cfg->encoder_core);
    a.ready = true;
    return ESP_OK;
}

esp_err_t tx_audio_encode_silence(uint8_t *out, uint16_t len)
{
    if (!a.ready || len != a.cfg.sdu_octets) {
        return ESP_ERR_INVALID_STATE;
    }
    /* A separate encoder instance so the live encoders' state is untouched. */
    void *h = NULL;
    int in_bytes = 0;
    esp_err_t err = lc3_open_any(&h, &in_bytes);
    if (err) {
        return err;
    }
    /* Own buffers: the live encoder task uses s_mono / s_lc3_out. 10 ms at up to 48 kHz. */
    static int16_t zeros[2 * TICK_OUT_FRAMES];
    static uint8_t enc[BCAST_MAX_SDU + 16];
    if (in_bytes <= 0 || in_bytes > (int)sizeof zeros) {
        esp_lc3_enc_close(h);
        return ESP_ERR_INVALID_SIZE;
    }
    memset(zeros, 0, sizeof zeros);
    esp_audio_enc_in_frame_t in = {.buffer = (uint8_t *)zeros, .len = (uint32_t)in_bytes};
    esp_audio_enc_out_frame_t o = {.buffer = enc, .len = sizeof enc};
    /* Two frames so the encoder's lookahead is flushed with silence too. */
    esp_audio_err_t e = esp_lc3_enc_process(h, &in, &o);
    if (e == ESP_AUDIO_ERR_OK) {
        o.len = sizeof enc;
        e = esp_lc3_enc_process(h, &in, &o);
    }
    esp_lc3_enc_close(h);
    if (e != ESP_AUDIO_ERR_OK || o.encoded_bytes != len) {
        return ESP_FAIL;
    }
    memcpy(out, enc, len);
    return ESP_OK;
}

void tx_audio_on_tick(void *arg)
{
#if CONFIG_AURACAST_TX_BENCH
    tx_bench_on_tick();
    return;
#endif
#if CONFIG_AURACAST_TX_TDM_IN
    tx_tdmin_on_tick();
    return;
#endif
    if (a.enc_task) {
        xTaskNotifyGive(a.enc_task);
    }
}

void tx_audio_set_input(tx_input_t input)
{
#if CONFIG_AURACAST_TX_BENCH
    ESP_LOGW(TAG, "input %d ignored: bench image (console: src auto|synth|tdm)", (int)input);
    return;
#endif
#if CONFIG_AURACAST_TX_TDM_IN
    a.input = input;
    tx_tdmin_set_input(input);
    return;
#endif
    a.input = input;
    ESP_LOGI(TAG, "input -> %d", (int)input);
}

tx_input_t tx_audio_get_input(void)
{
    return a.input;
}

void tx_audio_get_stats(tx_audio_stats_t *out)
{
#if CONFIG_AURACAST_TX_BENCH
    tx_bench_get_stats(out);
    return;
#endif
#if CONFIG_AURACAST_TX_TDM_IN
    tx_tdmin_get_stats(out);
    return;
#endif
    drift_stats_t ds;
    drift_get_stats(&a.drift, &ds);
    out->input_state = a.in_state;
    uint32_t frames = (uint32_t)(audio_ring_level(&a.ring) / FRAME_BYTES);
    out->ring_level_us = (uint32_t)((uint64_t)frames * 1000000u / IN_RATE);
    out->drift_mppm = ds.ppm_milli;
    out->slips = ds.slips;
    out->inserts = ds.inserts;
    out->resets = ds.underflows + ds.overflows;
    out->i2s_overruns = a.i2s_overruns;
    out->underruns = a.underruns;
    out->frames_encoded = a.frames_encoded;
    out->queue_full = a.queue_full;
    out->enc_us_avg = a.enc_us_avg;
    out->enc_us_max = a.enc_us_max;
}

esp_err_t tx_audio_set_slot_source(uint8_t slot, uint8_t tdm_slot)
{
#if CONFIG_AURACAST_TX_TDM_IN
    return a.ready ? tx_tdmin_set_slot_source(slot, tdm_slot) : ESP_ERR_INVALID_STATE;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t tx_audio_get_tdm_stats(tx_audio_tdm_stats_t *out)
{
#if CONFIG_AURACAST_TX_TDM_IN
    if (out == NULL || !a.ready) {
        return ESP_ERR_INVALID_STATE;
    }
    tx_tdmin_get_tdm_stats(out);
    return ESP_OK;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}
