/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * fw-p4-panelwire - proves the panel's pins and chooses the baud (ADR-0041, plan section 2). See
 * fw-p4-hub/components/hub_panel/include/panel_wire.h; what the bench reads is the "PANELWIRE" lines.
 */
#include "board.h"
#include "esp_chip_info.h"
#include "esp_log.h"
#include "esp_system.h"
#include "panel_wire_esp.h"
#include "sdkconfig.h"
#include "soc/boot_mode.h"
#include "soc/gpio_reg.h"
#include "soc/soc.h"

static const char *TAG = "panelwire";

void app_main(void)
{
    board_init(); /* the C6 held in reset, as on the hub, before anything drives GPIO6 */

    esp_chip_info_t chip;
    esp_chip_info(&chip);
    const uint32_t strap = REG_READ(GPIO_STRAP_REG);
    ESP_LOGI(TAG,
             "PANELWIRE boot: strap register 0x%lx (%s), reset reason %d, chip v%d.%d; the ROM's own line is "
             "'boot:0x...' at the top of this log",
             (unsigned long)strap, IS_1XXX(strap) ? "fast flash boot" : "NOT fast flash boot", (int)esp_reset_reason(),
             chip.revision / 100, chip.revision % 100);

    const panel_wire_esp_cfg_t cfg = {
        .uart_port = CONFIG_PANELWIRE_UART_PORT,
        .tx_gpio = CONFIG_PANELWIRE_TX_GPIO,
        .rx_gpio = CONFIG_PANELWIRE_RX_GPIO,
#if CONFIG_PANELWIRE_ROLE_LEADER
        .mode = PANEL_WIRE_LEADER,
#elif CONFIG_PANELWIRE_ROLE_FOLLOWER
        .mode = PANEL_WIRE_FOLLOWER,
#else
        .mode = PANEL_WIRE_LOOP,
#endif
        .seconds = CONFIG_PANELWIRE_SECONDS,
        .gap_ms = CONFIG_PANELWIRE_GAP_MS,
#if CONFIG_PANELWIRE_RX_PULLUP
        .rx_pullup = true,
#endif
        .priority = 5,
    };
    if (panel_wire_esp_start(&cfg) != ESP_OK) {
        ESP_LOGE(TAG, "PANELWIRE FAIL: no memory for the test's tasks");
    }
}
