/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * mon_audio — LC3 decode of BIS slot 0 + playback on the ES8311 (see mon_audio.h).
 *
 * The playback clock (I2S master from the S31 crystal) and the broadcast clock (the transmitter's
 * crystal) differ slightly; for a listening check it is enough to drop a frame when too much has
 * queued and to re-prime after an underrun.
 */
#include "mon_audio.h"

#include <string.h>

#include "sdkconfig.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "es8311_codec.h"
#include "esp_lc3_dec.h"

#include "audio_ring.h"
#include "board.h"

static const char *TAG = "mon_audio";

#define REC_MAX_SDU   155              /* largest BAP LC3 frame (48_6_x) */
#define REC_BYTES     160              /* [valid u8][len u8][data 155][pad 3] */
#define RING_BYTES    4096             /* 25 records = 250 ms at 10 ms frames */
#define START_FRAMES  3                /* prime 30 ms before starting playback */
#define MAX_BUFFERED  10               /* drop a frame above 100 ms of backlog */
#define MAX_PCM       480              /* 10 ms at 48 kHz, mono */

static struct {
    audio_ring_t ring;
    TaskHandle_t task;
    i2c_master_bus_handle_t i2c;
    i2s_chan_handle_t tx;
    esp_codec_dev_handle_t codec;
    int volume;

    volatile bool cfg_pending;
    volatile bool stop_pending;
    volatile uint32_t new_rate;
    volatile uint32_t new_frame_us;
    volatile uint16_t new_octets;

    void *dec;
    bool open;
    uint32_t rate;
    uint32_t frame_us;
    uint16_t octets;
    uint32_t codec_rate;
    mon_audio_stats_t st;
} a;

static uint8_t s_ring_mem[RING_BYTES];
static uint8_t s_rec[REC_BYTES];
static int16_t s_pcm[MAX_PCM];
static int16_t s_stereo[MAX_PCM * 2];

/* ------------------------------------------------------------------------- */

static void decoder_close(void)
{
    if (a.dec) {
        esp_lc3_dec_close(a.dec);
        a.dec = NULL;
    }
    a.open = false;
}

static void reconfigure(void)
{
    decoder_close();
    a.rate = a.new_rate;
    a.frame_us = a.new_frame_us;
    a.octets = a.new_octets;
    if (a.rate == 0 || a.frame_us == 0 || a.rate / 1000 * a.frame_us / 1000 > MAX_PCM) {
        ESP_LOGW(TAG, "unsupported stream %u Hz / %u us", (unsigned)a.rate, (unsigned)a.frame_us);
        return;
    }
    esp_lc3_dec_cfg_t c = ESP_LC3_DEC_CONFIG_DEFAULT();
    c.sample_rate = a.rate;
    c.channel = 1;
    c.bits_per_sample = 16;
    c.frame_dms = (uint8_t)(a.frame_us / 100);
    c.nbyte = a.octets;
    c.is_cbr = 1;
    c.len_prefixed = 0;
    c.enable_plc = 1;
    if (esp_lc3_dec_open(&c, sizeof c, &a.dec) != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "LC3 decoder open failed");
        a.dec = NULL;
        return;
    }
    if (a.codec_rate != a.rate) {
        if (a.codec_rate) {
            esp_codec_dev_close(a.codec);
        }
        esp_codec_dev_sample_info_t fs = {
            .bits_per_sample = 16,
            .channel = 2,
            .channel_mask = 0,
            .sample_rate = a.rate,
            .mclk_multiple = 0,
        };
        if (esp_codec_dev_open(a.codec, &fs) != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "codec open at %u Hz failed", (unsigned)a.rate);
            a.codec_rate = 0;
            decoder_close();
            return;
        }
        esp_codec_dev_set_out_vol(a.codec, a.volume);
        a.codec_rate = a.rate;
    }
    esp_codec_dev_set_out_mute(a.codec, false);
    a.open = true;
    ESP_LOGI(TAG, "playing BIS 0: LC3 %u Hz, %u us, %u B", (unsigned)a.rate, (unsigned)a.frame_us, a.octets);
}

static size_t samples_per_frame(void)
{
    return (size_t)(a.rate / 1000u * a.frame_us / 1000u);
}

static void play(const int16_t *mono, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        s_stereo[2 * i] = mono[i];
        s_stereo[2 * i + 1] = mono[i];
    }
    esp_codec_dev_write(a.codec, s_stereo, (int)(n * 2 * sizeof(int16_t))); /* blocks: paces the task */
}

static void audio_task(void *arg)
{
    bool primed = false;
    for (;;) {
        if (a.stop_pending) {
            a.stop_pending = false;
            decoder_close();
            if (a.codec_rate) {
                esp_codec_dev_set_out_mute(a.codec, true);
            }
            audio_ring_flush(&a.ring);
            primed = false;
        }
        if (a.cfg_pending) {
            a.cfg_pending = false;
            audio_ring_flush(&a.ring);
            reconfigure();
            primed = false;
        }
        if (!a.open) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
            continue;
        }

        size_t frames = audio_ring_level(&a.ring) / REC_BYTES;
        if (!primed) {
            if (frames < START_FRAMES) {
                vTaskDelay(pdMS_TO_TICKS(2));
                continue;
            }
            primed = true;
        }
        while (frames > MAX_BUFFERED) {
            audio_ring_skip(&a.ring, REC_BYTES);
            frames--;
            a.st.frames_dropped++;
        }
        size_t n = samples_per_frame();
        if (frames == 0) {
            memset(s_pcm, 0, n * sizeof(int16_t));
            play(s_pcm, n);
            a.st.underruns++;
            primed = false;
            continue;
        }
        audio_ring_read_all(&a.ring, s_rec, REC_BYTES);
        bool valid = s_rec[0] != 0;
        uint8_t len = s_rec[1];

        esp_audio_dec_in_raw_t raw = {
            .buffer = &s_rec[2],
            .len = valid ? len : a.octets,
            .consumed = 0,
            .frame_recover = valid ? ESP_AUDIO_DEC_RECOVERY_NONE : ESP_AUDIO_DEC_RECOVERY_PLC,
        };
        esp_audio_dec_out_frame_t out = {.buffer = (uint8_t *)s_pcm, .len = sizeof s_pcm};
        esp_audio_dec_info_t info;
        if (esp_lc3_dec_decode(a.dec, &raw, &out, &info) != ESP_AUDIO_ERR_OK || out.decoded_size == 0) {
            a.st.decode_errors++;
            memset(s_pcm, 0, n * sizeof(int16_t));
        } else {
            n = out.decoded_size / sizeof(int16_t);
            if (n > MAX_PCM) {
                n = MAX_PCM;
            }
        }
        if (!valid) {
            a.st.frames_concealed++;
        }
        play(s_pcm, n);
        a.st.frames_played++;
    }
}

/* ------------------------------------------------------------------------- */

esp_err_t mon_audio_init(int volume)
{
    memset(&a, 0, sizeof a);
    a.volume = volume;
    audio_ring_init(&a.ring, s_ring_mem, sizeof s_ring_mem);

    i2c_master_bus_config_t bc = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = BOARD_CODEC_SDA,
        .scl_io_num = BOARD_CODEC_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bc, &a.i2c);
    if (err) {
        ESP_LOGE(TAG, "I2C bus: %s", esp_err_to_name(err));
        return err;
    }

    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.auto_clear = true;
    err = i2s_new_channel(&cc, &a.tx, NULL);
    if (err) {
        return err;
    }
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(48000),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = BOARD_CODEC_MCLK,
            .bclk = BOARD_CODEC_BCLK,
            .ws = BOARD_CODEC_WS,
            .dout = BOARD_CODEC_DOUT,
            .din = I2S_GPIO_UNUSED,
        },
    };
    err = i2s_channel_init_std_mode(a.tx, &sc); /* esp_codec_dev enables/reconfigures it on open */
    if (err) {
        return err;
    }

    audio_codec_i2s_cfg_t i2s_cfg = {.port = I2S_NUM_0, .rx_handle = NULL, .tx_handle = a.tx};
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_cfg);
    audio_codec_i2c_cfg_t i2c_cfg = {.port = I2C_NUM_0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = a.i2c};
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    if (data_if == NULL || ctrl_if == NULL || gpio_if == NULL) {
        return ESP_FAIL;
    }
    es8311_codec_cfg_t es = {
        .ctrl_if = ctrl_if,
        .gpio_if = gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = BOARD_CODEC_PA,
        .pa_reverted = false,
        .master_mode = false,
        .use_mclk = true,
        .hw_gain = {.pa_voltage = 5.0f, .codec_dac_voltage = 3.3f, .pa_gain = 0.0f},
    };
    const audio_codec_if_t *codec_if = es8311_codec_new(&es);
    if (codec_if == NULL) {
        ESP_LOGE(TAG, "ES8311 not found on I2C");
        return ESP_ERR_NOT_FOUND;
    }
    esp_codec_dev_cfg_t dc = {.dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = codec_if, .data_if = data_if};
    a.codec = esp_codec_dev_new(&dc);
    if (a.codec == NULL) {
        return ESP_FAIL;
    }
    if (xTaskCreatePinnedToCore(audio_task, "mon_audio", 6144, NULL, 8, &a.task, 1) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "ES8311 speaker ready (volume %d)", volume);
    return ESP_OK;
}

void mon_audio_stream_started(uint32_t sample_rate_hz, uint32_t frame_us, uint16_t octets)
{
    a.new_rate = sample_rate_hz;
    a.new_frame_us = frame_us;
    a.new_octets = octets;
    a.cfg_pending = true;
    if (a.task) {
        xTaskNotifyGive(a.task);
    }
}

void mon_audio_stream_stopped(void)
{
    a.stop_pending = true;
    if (a.task) {
        xTaskNotifyGive(a.task);
    }
}

void mon_audio_push_sdu(const uint8_t *data, uint16_t len, bool valid)
{
    uint8_t rec[REC_BYTES];
    if (len > REC_MAX_SDU || (valid && data == NULL)) {
        valid = false;
        len = 0;
    }
    rec[0] = valid ? 1 : 0;
    rec[1] = (uint8_t)len;
    if (valid && len) {
        memcpy(&rec[2], data, len);
    }
    if (!audio_ring_write_all(&a.ring, rec, REC_BYTES)) {
        a.st.frames_dropped++;
    }
}

void mon_audio_get_stats(mon_audio_stats_t *out)
{
    *out = a.st;
}
