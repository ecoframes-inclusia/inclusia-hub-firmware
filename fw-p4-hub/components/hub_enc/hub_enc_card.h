/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/* hub_enc's encoder-card mode (CONFIG_HUB_ENC_MODE_CARD; docs/p4-enc.md section 10). */
#pragma once

#include "enc_wire.h"
#include "esp_err.h"

/**
 * Register with net_mcast as the encoder-card source (must run before net_mcast_start(): hub_app's order) and start
 * the link task: SPI2 master at cfg->clock_hz, 16 link channels. Returns the registration's error (the hub then
 * encodes as without the card).
 */
esp_err_t hub_enc_card_start(const enc_wire_cfg_t *cfg);
