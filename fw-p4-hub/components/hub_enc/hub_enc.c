/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* hub_enc: the hub end of the hub <-> encoder SPI link (docs/p4-enc.md): the wire test or the encoder card. */
#include "hub_enc.h"

#include "sdkconfig.h"

#if CONFIG_HUB_ENC
#include "board.h"
#include "enc_wire.h"
#include "esp_log.h"
#include "hub_enc_card.h"

/* The bench borrows the second S31's pins: bus B and link B must be off (-1) in the enc* variants. */
#define HUB_ENC_USES(pin)                                                                                  \
    ((pin) >= 0 && ((pin) == CONFIG_HUB_ENC_SCLK_GPIO || (pin) == CONFIG_HUB_ENC_MOSI_GPIO ||              \
                    (pin) == CONFIG_HUB_ENC_MISO_GPIO || (pin) == CONFIG_HUB_ENC_CS_GPIO ||                \
                    (pin) == CONFIG_HUB_ENC_READY_GPIO))
#if HUB_ENC_USES(BOARD_BUS0_BCLK) || HUB_ENC_USES(BOARD_BUS0_WS) || HUB_ENC_USES(BOARD_BUS0_DOUT) ||           \
    HUB_ENC_USES(BOARD_BUS1_BCLK) || HUB_ENC_USES(BOARD_BUS1_WS) || HUB_ENC_USES(BOARD_BUS1_DOUT) ||           \
    HUB_ENC_USES(BOARD_LINK0_TX) || HUB_ENC_USES(BOARD_LINK0_RX) || HUB_ENC_USES(BOARD_LINK1_TX) ||           \
    HUB_ENC_USES(BOARD_LINK1_RX)
#error "hub_enc: an encoder link pin is also an S31 bus or link pin; set BOARD_BUS1_* and BOARD_LINK1_* to -1"
#endif

static const char *TAG = "hub_enc";

esp_err_t hub_enc_start(void)
{
    const enc_wire_cfg_t cfg = {
        .sclk_gpio = CONFIG_HUB_ENC_SCLK_GPIO,
        .mosi_gpio = CONFIG_HUB_ENC_MOSI_GPIO,
        .miso_gpio = CONFIG_HUB_ENC_MISO_GPIO,
        .cs_gpio = CONFIG_HUB_ENC_CS_GPIO,
        .ready_gpio = CONFIG_HUB_ENC_READY_GPIO,
        .clock_hz = CONFIG_HUB_ENC_CLOCK_HZ ? (uint32_t)CONFIG_HUB_ENC_CLOCK_HZ : CONFIG_HUB_ENC_CLOCK_MHZ * 1000000u,
        .channels = CONFIG_HUB_ENC_CHANNELS,
        .input_delay_ns = CONFIG_HUB_ENC_INPUT_DELAY_NS,
        .report_s = CONFIG_HUB_ENC_REPORT_S,
        .core = CONFIG_HUB_ENC_CORE,
        .priority = CONFIG_HUB_ENC_PRIORITY,
    };
#if CONFIG_HUB_ENC_MODE_CARD
    esp_err_t err = hub_enc_card_start(&cfg);
#else
    esp_err_t err = enc_wire_master_start(&cfg);
#endif
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "encoder link not started: %s", esp_err_to_name(err));
    }
    return err;
}

#else

esp_err_t hub_enc_start(void)
{
    return ESP_OK;
}

#endif
