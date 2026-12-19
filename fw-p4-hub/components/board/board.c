/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "board.h"

#include "driver/gpio.h"
#include "esp_log.h"

void board_init(void)
{
#if CONFIG_BOARD_C6_ENABLE_GPIO >= 0
    /* The C6 only offers 2.4 GHz Wi-Fi, which would share the air with Auracast (study p.10, p.21). */
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BOARD_C6_ENABLE,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level(BOARD_C6_ENABLE, 0);
    ESP_LOGI("board", "ESP32-C6 held in reset (GPIO%d low)", BOARD_C6_ENABLE);
#endif
}
