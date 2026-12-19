/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * monitor_out — local listening on the P4 board's ES8311 codec + NS4150B speaker (study p.23, "local
 * listening"): one raw USB channel, or one broadcast exactly as it is sent to its S31 (routing,
 * stereo->mono mixes and routing-test tones included), at the presentation time T while T is on
 * (ADR-0015). Fed through two audio_hub taps (the raw USB tap and the local-output tap); plays on
 * I2S_NUM_2 on the clock audio_hub picked for the S31 buses
 * (audio_hub_stats_t.clk: the APLL at 256 or 384 fs, or the crystal; same source and MCLK multiple, so
 * nothing is retuned and the two run at the same rate). See docs/monitor-out.md.
 *
 * Start order: call monitor_out_start() AFTER audio_hub_start() (it reads the clock audio_hub picked,
 * and on the APLL the S31 buses must already hold it) and before the touchscreen UI creates its I2C
 * devices (both share I2C_NUM_0).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t monitor_out_start(void);

/**
 * Listen to raw USB input channel `usb_channel` (0-based; 0..usb_audio_channels()-1, i.e. 0..3, or
 * 0..7 in the 8-channel build, where each channel is one half of a stereo version); -1 = off
 * (speaker amplifier powered down, nothing consumed). A channel the card does not have plays nothing
 * (monitor_out_stats_t.no_source). Replaces any broadcast selection. A raw channel is never delayed:
 * while the presentation time T is on it plays about T - latency before the picture
 * (monitor_out_stats_t.early_ms); front ends say so (docs/monitor-out.md "Presentation time").
 */
void monitor_out_select(int usb_channel);

/* ---- additive API ---- */

/** Selected raw USB channel, -1 = none (off, or listening to a broadcast). */
int monitor_out_selected(void);

/** Speaker volume 0..100 (codec DAC volume). */
void monitor_out_set_volume(int volume);

typedef struct {
    bool ready;            /* codec found and opened */
    int channel;           /* raw USB channel listened to, -1 = none (off, or a broadcast) */
    uint32_t dropped;      /* 5 ms blocks the tap could not queue (playback task behind) */
    uint32_t underruns;    /* playback blocks padded with silence */
    /* Added 2026-09-26 (router-mix, 8-channel build). */
    int broadcast;         /* broadcast feed channel listened to, (board - 'A') * 2 + slot; -1 = none */
    bool no_source;        /* the selection names a channel its tap does not have: nothing plays */
    int volume;            /* speaker volume 0..100 (monitor_out_set_volume) */
    /* Added 2026-10-01 (presentation time T, ADR-0015). */
    uint32_t latency_us;   /* the local path's latency audio_hub holds to T: USB input -> speaker */
    bool latency_reported; /* latency_us is monitor_out's own report (false: audio_hub's estimate) */
    uint32_t presentation_ms; /* T in effect, 0 = off */
    int32_t early_ms;      /* how far ahead of T (i.e. of the picture) the selection plays; > 0 for a raw
                              USB channel while T is on (never delayed: T - latency_us), < 0 when a
                              broadcast plays behind T; 0 while T is off or nothing plays */
    /* Added 2026-10-08 (clicks on the kit speaker; docs/monitor-out.md "Clicks"). */
    uint32_t late;         /* 5 ms blocks of silence I2S2 played because the playback task was late (core 1
                              busy above it); each is a click, then the ring is trimmed back to the reported
                              latency. dropped and underruns are the tap's and the ring's side. */
} monitor_out_stats_t;

void monitor_out_get_stats(monitor_out_stats_t *out);

/**
 * Listen to a broadcast as it is sent (added 2026-09-26, router-mix): `feed_channel` =
 * (board - 'A') * 2 + slot, 0..3 (AUDIO_HUB_FEED_CHANNELS), the broadcast carried by that S31 board
 * and slot: what the Auracast listeners hear (routing, the mono mix of a stereo pair at -6 dB,
 * crossfades, routing-test beeps). Since 2026-10-01 from audio_hub_add_local_tap(): while the
 * presentation time T is on, the speaker plays it at T, with the picture (ADR-0015); while T is off,
 * sample for sample the broadcast feed. -1 = off. Replaces any USB channel selection.
 */
void monitor_out_select_broadcast(int feed_channel);

/** Selected broadcast feed channel, -1 = none (off, or listening to a raw USB channel). */
int monitor_out_selected_broadcast(void);

#ifdef __cplusplus
}
#endif
