/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_tdmin - the TDM show input of fw-s31-tx (CONFIG_AURACAST_TX_TDM_IN; tx_audio.h, the additions of
 * 2026-10-24). Internal to tx_audio: tx_audio.c calls these in a TDM build instead of its I2S stereo path.
 * Compiled in every build so the code cannot rot; linked only into TDM builds.
 */
#pragma once

#include "tx_audio.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Everything allocated and started (cfg checked by tx_audio_init). */
esp_err_t tx_tdmin_start(const tx_audio_cfg_t *cfg);

void tx_tdmin_on_tick(void);
void tx_tdmin_set_input(tx_input_t input);
void tx_tdmin_get_stats(tx_audio_stats_t *out);
esp_err_t tx_tdmin_set_slot_source(uint8_t slot, uint8_t tdm_slot);
void tx_tdmin_get_tdm_stats(tx_audio_tdm_stats_t *out);

#ifdef __cplusplus
}
#endif
