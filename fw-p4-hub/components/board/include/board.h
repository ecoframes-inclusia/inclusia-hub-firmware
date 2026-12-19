/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * board — the only place that knows GPIO numbers for fw-p4-hub (Waveshare ESP32-P4-Module-DEV-KIT).
 */
#pragma once

#include "sdkconfig.h"

#define BOARD_BUS0_BCLK   CONFIG_BOARD_BUS0_BCLK_GPIO
#define BOARD_BUS0_WS     CONFIG_BOARD_BUS0_WS_GPIO
#define BOARD_BUS0_DOUT   CONFIG_BOARD_BUS0_DOUT_GPIO
#define BOARD_LINK0_UART  CONFIG_BOARD_LINK0_UART_PORT
#define BOARD_LINK0_TX    CONFIG_BOARD_LINK0_TX_GPIO
#define BOARD_LINK0_RX    CONFIG_BOARD_LINK0_RX_GPIO

#define BOARD_BUS1_BCLK   CONFIG_BOARD_BUS1_BCLK_GPIO
#define BOARD_BUS1_WS     CONFIG_BOARD_BUS1_WS_GPIO
#define BOARD_BUS1_DOUT   CONFIG_BOARD_BUS1_DOUT_GPIO
#define BOARD_LINK1_UART  CONFIG_BOARD_LINK1_UART_PORT
#define BOARD_LINK1_TX    CONFIG_BOARD_LINK1_TX_GPIO
#define BOARD_LINK1_RX    CONFIG_BOARD_LINK1_RX_GPIO

#define BOARD_C6_ENABLE   CONFIG_BOARD_C6_ENABLE_GPIO

/** Put on-board peripherals in their show state (C6 co-processor held off). */
void board_init(void);
