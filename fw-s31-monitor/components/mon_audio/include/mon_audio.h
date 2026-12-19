/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * mon_audio — local listening for fw-s31-monitor: LC3-decode BIS slot 0 of the monitored broadcast
 * and play it on the board's ES8311 codec + NS4150B amplifier (operator check, not measurement).
 *
 * The Bluetooth callbacks only copy SDUs into a lock-free ring (mon_audio_push_sdu); decoding and
 * the blocking I2S writes happen in a task on core 1.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t frames_played;
    uint32_t frames_concealed;  /* lost/erroneous SDUs replaced by LC3 packet loss concealment */
    uint32_t frames_dropped;    /* ring full or too much latency built up */
    uint32_t underruns;         /* speaker needed audio the ring did not have */
    uint32_t decode_errors;
} mon_audio_stats_t;

/** Set up I2C, I2S and the ES8311 (speaker stays muted until a stream starts). */
esp_err_t mon_audio_init(int volume);

/** Stack-task callbacks (non-blocking). */
void mon_audio_stream_started(uint32_t sample_rate_hz, uint32_t frame_us, uint16_t octets);
void mon_audio_stream_stopped(void);
void mon_audio_push_sdu(const uint8_t *data, uint16_t len, bool valid);

void mon_audio_get_stats(mon_audio_stats_t *out);

#ifdef __cplusplus
}
#endif
