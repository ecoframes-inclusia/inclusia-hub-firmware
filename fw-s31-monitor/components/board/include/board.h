/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * board — the only place that knows GPIO numbers for fw-s31-monitor.
 * Change pins in menuconfig ("Board: ESP32-S31-Function-CoreBoard-1 pins (monitor)") and commit the
 * resulting line in sdkconfig.defaults; see docs/hardware/s31-coreboard.md.
 */
#pragma once

#include "sdkconfig.h"

#define BOARD_LINK_UART     CONFIG_BOARD_LINK_UART_PORT
#define BOARD_LINK_RX       CONFIG_BOARD_LINK_RX_GPIO
#define BOARD_LINK_TX       CONFIG_BOARD_LINK_TX_GPIO

#define BOARD_CODEC_SDA     CONFIG_BOARD_CODEC_I2C_SDA_GPIO
#define BOARD_CODEC_SCL     CONFIG_BOARD_CODEC_I2C_SCL_GPIO
#define BOARD_CODEC_MCLK    CONFIG_BOARD_CODEC_I2S_MCLK_GPIO
#define BOARD_CODEC_BCLK    CONFIG_BOARD_CODEC_I2S_BCLK_GPIO
#define BOARD_CODEC_WS      CONFIG_BOARD_CODEC_I2S_WS_GPIO
#define BOARD_CODEC_DOUT    CONFIG_BOARD_CODEC_I2S_DOUT_GPIO
#define BOARD_CODEC_PA      CONFIG_BOARD_CODEC_PA_GPIO
