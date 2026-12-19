/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * board — the only place that knows GPIO numbers for fw-s31-tx.
 * Change pins in menuconfig ("Board: ESP32-S31-Function-CoreBoard-1 pins") and commit the
 * resulting line in sdkconfig.defaults; see docs/hardware/s31-coreboard.md and docs/hardware/wiring.md.
 */
#pragma once

#include "sdkconfig.h"

#define BOARD_I2S_BCLK      CONFIG_BOARD_I2S_BCLK_GPIO
#define BOARD_I2S_WS        CONFIG_BOARD_I2S_WS_GPIO
#define BOARD_I2S_DIN       CONFIG_BOARD_I2S_DIN_GPIO

#define BOARD_LINK_UART     CONFIG_BOARD_LINK_UART_PORT
#define BOARD_LINK_RX       CONFIG_BOARD_LINK_RX_GPIO
#define BOARD_LINK_TX       CONFIG_BOARD_LINK_TX_GPIO

#define BOARD_STATUS_LED    CONFIG_BOARD_STATUS_LED_GPIO
