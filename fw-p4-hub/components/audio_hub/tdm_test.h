/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tdm_test - Test 3.1a, the P4 half of ADR-0021 (variant tdmtest, CONFIG_AUDIO_HUB_TDMTEST; bench only,
 * never in a show build). Runbook: docs/runbooks/tdm-bus-test.md. Private to audio_hub.
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Called by audio_hub_start() in the tdmtest build instead of starting the two I2S buses: keeps the
 * ES8311 and its speaker amplifier silent (case T7's sequence, once), starts the console reader (UART
 * console: "tdm t1" ... "tdm t7", "tdm stop"), the 5 s statistics and the boot case
 * (CONFIG_AUDIO_HUB_TDMTEST_BOOT_CASE). Errors of the codec or the console are logged only.
 * ESP_ERR_NOT_SUPPORTED in every other build.
 */
esp_err_t tdm_test_start(void);

#ifdef __cplusplus
}
#endif
