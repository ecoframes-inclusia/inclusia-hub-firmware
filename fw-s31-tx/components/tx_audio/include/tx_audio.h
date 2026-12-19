/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * tx_audio — audio path of fw-s31-tx (ADR-0004):
 *
 *   I2S slave RX (48 kHz stereo) ──► audio_ring ──► [enc task, SIMD core, paced by the BT tick]
 *        drift controller: take 480±1 frames ─► stretch to 480 ─► split L/R ─► 48→24 kHz
 *        ─► LC3 encode (one encoder per slot) ─► bcast_push_frame(slot)
 *
 *   The synthetic input replaces the I2S ring with identification tones: broadcast N plays a
 *   steady tone with N short beeps every 2 s, so a listener can tell the broadcasts apart
 *   (Phase-0 receiver test, bench work before the P4 is wired).
 */
#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TX_AUDIO_MAX_SLOTS 4

/* Added 2026-10-24 (the TDM input; see the additions at the end of this file). */
#define TX_AUDIO_HAS_TDM_INPUT 1
#define TX_AUDIO_TDM_SLOTS     4    /* bus A */
#define TX_AUDIO_MAX_ENCODERS  6    /* on-air slots one board can feed (the controller's 6 BIS) */
#define TX_AUDIO_SLOT_NOT_FED  0xFF /* slot map: no TDM slot, the slot sends the silence frame */

typedef enum {
    TX_INPUT_I2S = 0,      /* values match link_input_source_t */
    TX_INPUT_TONE = 1,
    TX_INPUT_SILENCE = 2,
} tx_input_t;

typedef enum {
    TX_IN_NO_CLOCK = 0,    /* values match link_input_state_t */
    TX_IN_LOCKING = 1,
    TX_IN_LOCKED = 2,
} tx_input_state_t;

typedef struct {
    uint8_t slot_count;
    uint8_t slot_channel[TX_AUDIO_MAX_SLOTS]; /* I2S channel feeding the slot: 0 = left, 1 = right */
    uint8_t slot_ident[TX_AUDIO_MAX_SLOTS];   /* synthetic input: beeps per period (1..4) */
    tx_input_t input;
    uint16_t sdu_octets;                      /* LC3 frame size (60 for 24_2_x) */
    uint32_t out_rate_hz;                     /* 24000 */
    uint32_t frame_us;                        /* 10000 */
    int i2s_bclk_gpio;
    int i2s_ws_gpio;
    int i2s_din_gpio;
    int encoder_core;
    /* Added 2026-10-24 (TX_AUDIO_HAS_TDM_INPUT, see the additions at the end of this file). */
    uint8_t in_mode;                          /* tx_in_mode_t; 0 = the build's input path */
    uint8_t slot_map_set;                     /* 0: on-air slot k takes TDM slot k (slots 4-5 none); 1: slot_tdm[] */
    uint8_t slot_tdm[TX_AUDIO_MAX_ENCODERS];  /* TDM slot 0..3 of on-air slot k, or TX_AUDIO_SLOT_NOT_FED */
} tx_audio_cfg_t;

typedef struct {
    tx_input_state_t input_state;
    uint32_t ring_level_us;     /* I2S ring fill, the controlled latency */
    int32_t drift_mppm;         /* estimated P4-vs-S31 clock offset, milli-ppm */
    uint32_t slips;             /* frames dropped by the drift controller */
    uint32_t inserts;           /* frames added by the drift controller */
    uint32_t resets;            /* hard-limit resets (dropout / relock) */
    uint32_t i2s_overruns;      /* I2S data lost because the ring was full */
    uint32_t underruns;         /* encoder needed input the ring did not have */
    uint32_t frames_encoded;    /* LC3 frames produced (all slots) */
    uint32_t queue_full;        /* frames the broadcast queue refused */
    uint32_t enc_us_avg;        /* average encoder work per 10 ms tick, all slots */
    uint32_t enc_us_max;
} tx_audio_stats_t;

/** Allocate everything, create the tasks. Call after bcast_init(). */
esp_err_t tx_audio_init(const tx_audio_cfg_t *cfg);

/** Encode one frame of digital silence (for bcast_set_silence_frame()). */
esp_err_t tx_audio_encode_silence(uint8_t *out, uint16_t len);

/** bcast tick callback (ISO task context): only notifies the encoder task. */
void tx_audio_on_tick(void *arg);

void tx_audio_set_input(tx_input_t input);
tx_input_t tx_audio_get_input(void);

void tx_audio_get_stats(tx_audio_stats_t *out);

/* ---- Additions 2026-10-24 (tx-audio-api): the TDM input of ADR-0021 and a slot map ---------------------
 *
 * TX_AUDIO_HAS_TDM_INPUT: the show input can be the P4's TDM bus A instead of the I2S stereo link: the
 * S31 as TDM slave, TX_AUDIO_TDM_SLOTS slots of 24 bits at 48 kHz on the P4's clock (left-aligned in 32-bit
 * slots at BCLK 6.144 MHz, or 24-bit slots at 4.608 MHz; Kconfig AURACAST_TX_TDM_SLOT_BITS), on the same
 * three pins as the I2S input (i2s_bclk/ws/din_gpio).
 *
 *   TDM slave RX (core 0) -> ring -> [enc task, core 1, paced by the BT tick]
 *       ADR-0004 drift controller: take 480 +-1 frames -> stretch all 4 slots to 480 (cubic)
 *       -> per encoder: its TDM slot (48 kHz: as it is; 24 kHz: half-band 48 -> 24) -> LC3 -> its slot(s)
 *
 * Every on-air slot (each slot bcast carries, bcast_slot_count(), which may exceed slot_count) takes one TDM
 * slot through the slot map; on-air slots that take the same TDM slot share one encoder (identical frames).
 * At most CONFIG_AURACAST_TX_TDM_ENCODERS encoders; a slot left without one gets the silence frame. The
 * broadcast's rate is the encoders' rate (24 or 48 kHz, 10 ms). Names, languages and start/stop stay with
 * tx_app and the P4 (the link), as with the I2S input.
 *
 * A build has one input path: the TDM input with CONFIG_AURACAST_TX_TDM_IN (variant tdmin), the I2S stereo
 * input otherwise. The fields below go at the end of tx_audio_cfg_t; a zero-initialised configuration (as
 * tx_app's designated initialiser) means "the build's input, on-air slot k from TDM slot k".
 */
/* TX_AUDIO_HAS_TDM_INPUT, TX_AUDIO_TDM_SLOTS, TX_AUDIO_MAX_ENCODERS and TX_AUDIO_SLOT_NOT_FED are defined at
 * the top (tx_audio_cfg_t uses them); tx_audio_cfg_t ends with in_mode, slot_map_set and slot_tdm[]. */

typedef enum {
    TX_IN_MODE_BUILD = 0,      /* the build's input path (0: what an older caller's configuration means) */
    TX_IN_MODE_I2S_STEREO = 1, /* 48 kHz 16-bit stereo, slot_channel[] picks L/R: not in a TDM build */
    TX_IN_MODE_TDM4 = 2,       /* bus A, 4 x 24 bits, slot_tdm[] picks the TDM slot: TDM builds only */
} tx_in_mode_t;

typedef struct {
    float rms_dbfs;      /* RMS over the last window (DSP_DBFS_FLOOR -120 = digital silence) */
    float peak_dbfs;     /* largest sample of the last window */
    uint32_t quiet_ms;   /* time of the last window in 5 ms blocks under -60 dBFS RMS */
    uint32_t zero_ms;    /* time of the last window in 5 ms blocks of exact digital zeros */
    uint32_t clips;      /* samples at full scale, since the input started */
    uint32_t low_byte;   /* 32-bit slots: words whose low byte is not 0 (24-in-32 placement), since start */
} tx_audio_slot_health_t;

typedef struct {
    tx_input_state_t input_state;
    tx_input_t input;            /* what the encoders take (tx_audio_set_input) */
    uint8_t slot_bits;           /* TDM slot width, 32 or 24 */
    uint8_t slots_fed;           /* on-air slots with an encoder */
    uint8_t encoders;            /* LC3 encoders running (distinct TDM slots of the fed slots) */
    uint8_t slot_src[TX_AUDIO_MAX_ENCODERS]; /* TDM slot of on-air slot k, TX_AUDIO_SLOT_NOT_FED */
    int32_t rate_mppm;           /* TDM frame rate against the S31 clock since the clock came, milli-ppm */
    int32_t drift_mppm;          /* the drift controller's estimate (as tx_audio_stats_t) */
    uint32_t window_ms;          /* length of the window of the slot figures below */
    uint32_t dma_overflows;      /* I2S driver RX queue overflows (data lost before the ring) */
    uint32_t ring_overflows;     /* 5 ms blocks the ring refused (encoder task stalled or not running) */
    uint32_t shorts;             /* drift underflows: a tick without enough input (silence, then prefill) */
    uint32_t overflow_resets;    /* drift overflows: excess input dropped at once */
    uint32_t clock_losses;       /* the P4's clock stopped while running */
    tx_audio_slot_health_t slot[TX_AUDIO_TDM_SLOTS];
} tx_audio_tdm_stats_t;

/** TDM input: on-air slot `slot` takes TDM slot `tdm_slot` (0..3, or TX_AUDIO_SLOT_NOT_FED for the silence
 *  frame) from the next tick on: for the P4's choice per slot (link SET_BROADCAST i2s_channel). Lock-free:
 *  the encoder task re-plans its encoders between two ticks, without allocating (an encoder that changes
 *  source starts from its own history: one transition frame). ESP_ERR_NOT_SUPPORTED without the TDM input,
 *  ESP_ERR_INVALID_ARG for a slot or TDM slot out of range. */
esp_err_t tx_audio_set_slot_source(uint8_t slot, uint8_t tdm_slot);

/** TDM input: input health per TDM slot and of the bus. ESP_ERR_NOT_SUPPORTED without the TDM input. */
esp_err_t tx_audio_get_tdm_stats(tx_audio_tdm_stats_t *out);

#ifdef __cplusplus
}
#endif
