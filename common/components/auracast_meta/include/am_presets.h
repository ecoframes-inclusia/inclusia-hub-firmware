/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * am_presets — BAP broadcast LC3 configuration presets (BAP Table 6.4) and the
 * Public Broadcast Profile quality class of each preset.
 *
 * Values cross-checked against Zephyr include/zephyr/bluetooth/audio/bap_lc3_preset.h
 * (BT_BAP_LC3_BROADCAST_PRESET_*), see docs/auracast-metadata.md.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    /* Low latency (…_1) */
    AM_PRESET_8_1_1 = 0,
    AM_PRESET_8_2_1,
    AM_PRESET_16_1_1,
    AM_PRESET_16_2_1,
    AM_PRESET_24_1_1,
    AM_PRESET_24_2_1,
    AM_PRESET_32_1_1,
    AM_PRESET_32_2_1,
    AM_PRESET_441_1_1,
    AM_PRESET_441_2_1,
    AM_PRESET_48_1_1,
    AM_PRESET_48_2_1,
    AM_PRESET_48_3_1,
    AM_PRESET_48_4_1,
    AM_PRESET_48_5_1,
    AM_PRESET_48_6_1,
    /* High reliability (…_2) */
    AM_PRESET_8_1_2,
    AM_PRESET_8_2_2,
    AM_PRESET_16_1_2,
    AM_PRESET_16_2_2,
    AM_PRESET_24_1_2,
    AM_PRESET_24_2_2,
    AM_PRESET_32_1_2,
    AM_PRESET_32_2_2,
    AM_PRESET_441_1_2,
    AM_PRESET_441_2_2,
    AM_PRESET_48_1_2,
    AM_PRESET_48_2_2,
    AM_PRESET_48_3_2,
    AM_PRESET_48_4_2,
    AM_PRESET_48_5_2,
    AM_PRESET_48_6_2,
    AM_PRESET_COUNT
} am_preset_id_t;

/** Public Broadcast Profile quality class of a configuration. */
typedef enum {
    AM_PBP_QUALITY_NONE = 0, /* neither SQ nor HQ */
    AM_PBP_QUALITY_SQ = 1,   /* Standard Quality: 16_2_x, 24_2_x (BAP sink-mandatory) */
    AM_PBP_QUALITY_HQ = 2,   /* High Quality: 48_x_x (PBP Table 4.2) */
} am_pbp_quality_t;

typedef struct {
    am_preset_id_t id;
    const char *name;                /* "24_2_1" */
    uint32_t sampling_hz;            /* 24000 */
    uint16_t frame_duration_us;      /* nominal LC3 frame: 7500 or 10000 */
    uint16_t octets_per_frame;       /* = SDU size for 1 channel, 1 frame per SDU */
    uint32_t sdu_interval_us;        /* 10000 (8163 / 10884 for the framed 44.1 kHz sets) */
    bool framed;
    uint8_t rtn;                     /* retransmission number */
    uint8_t max_transport_latency_ms;
    uint32_t presentation_delay_us;  /* 40000 for every broadcast preset */
    bool high_reliability;           /* the …_2 sets */
} am_preset_t;

/** Preset by id; NULL if out of range. */
const am_preset_t *am_preset_get(am_preset_id_t id);

/** Preset by name ("24_2_1", case-sensitive); NULL if unknown. */
const am_preset_t *am_preset_find(const char *name);

/** LC3 bitrate of one channel in bit/s (octets * 8 / SDU interval). */
uint32_t am_preset_bitrate_bps(const am_preset_t *p);

/** PBP quality class (SQ for 16_2_x/24_2_x, HQ for 48_x_x, NONE otherwise). */
am_pbp_quality_t am_preset_pbp_quality(const am_preset_t *p);

#ifdef __cplusplus
}
#endif
