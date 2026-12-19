/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * fw-p4-enc entry point: the second ESP32-P4, the phone-stream encoder (ADR-0032 P4 B; contract
 * docs/p4-enc.md). The default image is the encoder over the SPI link (encoder.c, section 11); bench variants:
 * the SPI wire test's encoder end (wireslave) and hub end (wiremaster), and the Opus capacity bench on its own
 * (enccap.c, no SPI link).
 */
#include "enc_wire.h"
#include "enccap.h"
#include "encoder.h"
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "fw_p4_enc";

void app_main(void)
{
#if CONFIG_ENC_ROLE_CAP
    ESP_LOGI(TAG, "fw-p4-enc: Opus capacity bench (" CONFIG_ENC_CAP_IMAGE "), no SPI link");
    ESP_ERROR_CHECK(enccap_start());
    return;
#elif CONFIG_ENC_ROLE_ENCODER
    ESP_LOGI(TAG, "fw-p4-enc: the encoder (contract p4-enc-link, docs/p4-enc.md section 11)");
    ESP_ERROR_CHECK(encoder_start());
    return;
#else
    enc_wire_cfg_t cfg = {
        .sclk_gpio = CONFIG_ENC_LINK_SCLK_GPIO,
        .mosi_gpio = CONFIG_ENC_LINK_MOSI_GPIO,
        .miso_gpio = CONFIG_ENC_LINK_MISO_GPIO,
        .cs_gpio = CONFIG_ENC_LINK_CS_GPIO,
        .ready_gpio = CONFIG_ENC_LINK_READY_GPIO,
        .report_s = CONFIG_ENC_WIRE_REPORT_S,
        .core = 1,
        .priority = 10,
    };
#if CONFIG_ENC_ROLE_WIREMASTER
    cfg.clock_hz = CONFIG_ENC_WIRE_CLOCK_HZ ? (uint32_t)CONFIG_ENC_WIRE_CLOCK_HZ : CONFIG_ENC_WIRE_CLOCK_MHZ * 1000000u;
    cfg.channels = CONFIG_ENC_WIRE_CHANNELS;
    cfg.input_delay_ns = CONFIG_ENC_WIRE_INPUT_DELAY_NS;
    ESP_LOGI(TAG, "fw-p4-enc: wire test, hub end (master)");
    ESP_ERROR_CHECK(enc_wire_master_start(&cfg));
#else
    ESP_LOGI(TAG, "fw-p4-enc: wire test, encoder end (slave)");
    ESP_ERROR_CHECK(enc_wire_slave_start(&cfg));
#endif
#endif
}
