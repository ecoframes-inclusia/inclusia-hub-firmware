/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_bench - the S31 bench image (CONFIG_AURACAST_TX_BENCH; never a show). tx_audio_init() hands over to
 * it, so tx_app, the control link and the broadcast component run exactly as in the show build; only
 * the audio path differs:
 *
 *   I2S1 TDM slave, bus A (4 slots, 24 bits) ─► per-slot pattern check ─┐
 *   synthetic 24-bit source (4 tones + noise) ───────────────────────────┴► input (auto/synth/tdm)
 *     ─► [lc3 task, encoder core, paced by the BT tick] 48->24 kHz ─► N LC3 encodes ─► bcast slots
 *     ─► [opus task] M Opus encodes (48 kHz mono, 20 ms, CBR), 24 -> 16 bits, frames counted and dropped
 *
 * N, M and the formats are set from the UART console without a reflash; every 5 s the log carries the
 * CPU load, encode times, deadline misses, Bluetooth counters, the TDM check and the free RAM.
 * Runbook: docs/runbooks/s31-audio-tdm24-bench.md.
 */
#pragma once

#include "esp_err.h"
#include "tx_audio.h"

/** Starts the bench (tasks, console, I2S); called by tx_audio_init() in a bench build. */
esp_err_t tx_bench_start(const tx_audio_cfg_t *cfg);

/** The broadcast's tick (ISO task context): notify only. */
void tx_bench_on_tick(void);

/** Figures for tx_app's status and summary lines. */
void tx_bench_get_stats(tx_audio_stats_t *out);
