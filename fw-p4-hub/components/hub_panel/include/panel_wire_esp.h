/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * panel_wire on a UART: the standalone image fw-p4-panelwire and, for T2 with the encoder link running, the real hub.
 * ESP-IDF only.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "panel_wire.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int uart_port;
    int tx_gpio;
    int rx_gpio;
    panel_wire_mode_t mode;
    uint32_t seconds;
    uint32_t gap_ms;
    bool rx_pullup; /* the chip's own pull-up on RX: a pin with none on the board (the third kit's GPIO21) */
    unsigned priority;
} panel_wire_esp_cfg_t;

/** Starts the test's tasks on core 1 (the driver is installed there too) and returns. */
esp_err_t panel_wire_esp_start(const panel_wire_esp_cfg_t *cfg);

#ifdef __cplusplus
}
#endif
