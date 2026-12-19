/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * hub_enc — the hub end of the hub <-> encoder SPI link (p4-enc; contract p4-enc-link, docs/p4-enc.md).
 *
 * hub_app calls hub_enc_start() once at start-up. With CONFIG_HUB_ENC off (every show build) it does
 * nothing and returns ESP_OK. With it on (the bench variants enc*) it starts the link task: today the
 * wire test (docs/p4-enc.md section 8); the encoder's frames to net_mcast follow in later sessions.
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Start the link (no-op unless CONFIG_HUB_ENC). Never fatal: the hub runs on without it. */
esp_err_t hub_enc_start(void);

#ifdef __cplusplus
}
#endif
