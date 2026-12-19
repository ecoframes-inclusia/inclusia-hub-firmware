/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * line_dac: the PCM5122 of the line out over the shared I2C bus (variant dac5122; docs/runbooks/p4-audio-dac5122.md).
 * Boot set-up, the 10 s check and the console's bench settings; audio_hub.c owns the audio side (bus B, the slots,
 * the delay). Never called from the audio task: every call may wait for the I2C bus.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "audio_hub.h"
#include "esp_err.h"
#include "hub_line.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Boot: find the PCM5122 at PCM5122_I2C_ADDR, set it up with cfg, wait for its run state (up to 300 ms) and log one
 *  line with what it found (the ACK, the read-back, the power state, the PLL lock, the clock flags, the analog mute).
 *  ESP_OK when it answered and took the set-up; otherwise the line out is absent (nothing else changes). */
esp_err_t line_dac_start(const pcm5122_cfg_t *cfg, const char *where);

/** Monitor task, every 10 s: read the DAC; a change of its state is one log line; three failed reads in a row =
 *  AUDIO_HUB_LINE_ERROR; a board that answers again, or lost its set-up (power cycle), is set up again. */
void line_dac_poll(void);

bool line_dac_present(void);
/** AUDIO_HUB_LINE_ABSENT, AUDIO_HUB_LINE_ERROR, or AUDIO_HUB_LINE_ON for a DAC that answers (audio_hub makes it OFF
 *  for stream 0). */
audio_hub_line_state_t line_dac_state(void);
void line_dac_cfg(pcm5122_cfg_t *out);

/* The console (bench; not kept over a restart): ESP_ERR_INVALID_STATE without a DAC. */
esp_err_t line_dac_set_level(int level_db);
esp_err_t line_dac_set_mute(bool muted);
esp_err_t line_dac_set_aofs(uint8_t aofs);
esp_err_t line_dac_set_bckp(bool on);
/** Print the DAC's registers now (the console's "hub dac"). */
void line_dac_print(void);

#ifdef __cplusplus
}
#endif
