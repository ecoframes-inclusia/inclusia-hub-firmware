/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "am_presets.h"

#include <string.h>

#define LL(id_, name_, hz_, dur_, oct_, sdu_, framed_, rtn_, lat_)                                                  \
    [id_] = {.id = id_, .name = name_, .sampling_hz = hz_, .frame_duration_us = dur_, .octets_per_frame = oct_,  \
             .sdu_interval_us = sdu_, .framed = framed_, .rtn = rtn_, .max_transport_latency_ms = lat_,         \
             .presentation_delay_us = 40000u, .high_reliability = false}
#define HR(id_, name_, hz_, dur_, oct_, sdu_, framed_, rtn_, lat_)                                                  \
    [id_] = {.id = id_, .name = name_, .sampling_hz = hz_, .frame_duration_us = dur_, .octets_per_frame = oct_,  \
             .sdu_interval_us = sdu_, .framed = framed_, .rtn = rtn_, .max_transport_latency_ms = lat_,         \
             .presentation_delay_us = 40000u, .high_reliability = true}

/* BAP v1.0.1 Table 6.4 — broadcast audio stream configuration settings. */
static const am_preset_t presets[AM_PRESET_COUNT] = {
    LL(AM_PRESET_8_1_1, "8_1_1", 8000u, 7500u, 26u, 7500u, false, 2u, 8u),
    LL(AM_PRESET_8_2_1, "8_2_1", 8000u, 10000u, 30u, 10000u, false, 2u, 10u),
    LL(AM_PRESET_16_1_1, "16_1_1", 16000u, 7500u, 30u, 7500u, false, 2u, 8u),
    LL(AM_PRESET_16_2_1, "16_2_1", 16000u, 10000u, 40u, 10000u, false, 2u, 10u),
    LL(AM_PRESET_24_1_1, "24_1_1", 24000u, 7500u, 45u, 7500u, false, 2u, 8u),
    LL(AM_PRESET_24_2_1, "24_2_1", 24000u, 10000u, 60u, 10000u, false, 2u, 10u),
    LL(AM_PRESET_32_1_1, "32_1_1", 32000u, 7500u, 60u, 7500u, false, 2u, 8u),
    LL(AM_PRESET_32_2_1, "32_2_1", 32000u, 10000u, 80u, 10000u, false, 2u, 10u),
    LL(AM_PRESET_441_1_1, "441_1_1", 44100u, 7500u, 97u, 8163u, true, 4u, 24u),
    LL(AM_PRESET_441_2_1, "441_2_1", 44100u, 10000u, 130u, 10884u, true, 4u, 31u),
    LL(AM_PRESET_48_1_1, "48_1_1", 48000u, 7500u, 75u, 7500u, false, 4u, 15u),
    LL(AM_PRESET_48_2_1, "48_2_1", 48000u, 10000u, 100u, 10000u, false, 4u, 20u),
    LL(AM_PRESET_48_3_1, "48_3_1", 48000u, 7500u, 90u, 7500u, false, 4u, 15u),
    LL(AM_PRESET_48_4_1, "48_4_1", 48000u, 10000u, 120u, 10000u, false, 4u, 20u),
    LL(AM_PRESET_48_5_1, "48_5_1", 48000u, 7500u, 117u, 7500u, false, 4u, 15u),
    LL(AM_PRESET_48_6_1, "48_6_1", 48000u, 10000u, 155u, 10000u, false, 4u, 20u),

    HR(AM_PRESET_8_1_2, "8_1_2", 8000u, 7500u, 26u, 7500u, false, 4u, 45u),
    HR(AM_PRESET_8_2_2, "8_2_2", 8000u, 10000u, 30u, 10000u, false, 4u, 60u),
    HR(AM_PRESET_16_1_2, "16_1_2", 16000u, 7500u, 30u, 7500u, false, 4u, 45u),
    HR(AM_PRESET_16_2_2, "16_2_2", 16000u, 10000u, 40u, 10000u, false, 4u, 60u),
    HR(AM_PRESET_24_1_2, "24_1_2", 24000u, 7500u, 45u, 7500u, false, 4u, 45u),
    HR(AM_PRESET_24_2_2, "24_2_2", 24000u, 10000u, 60u, 10000u, false, 4u, 60u),
    HR(AM_PRESET_32_1_2, "32_1_2", 32000u, 7500u, 60u, 7500u, false, 4u, 45u),
    HR(AM_PRESET_32_2_2, "32_2_2", 32000u, 10000u, 80u, 10000u, false, 4u, 60u),
    HR(AM_PRESET_441_1_2, "441_1_2", 44100u, 7500u, 97u, 8163u, true, 4u, 54u),
    HR(AM_PRESET_441_2_2, "441_2_2", 44100u, 10000u, 130u, 10884u, true, 4u, 60u),
    HR(AM_PRESET_48_1_2, "48_1_2", 48000u, 7500u, 75u, 7500u, false, 4u, 50u),
    HR(AM_PRESET_48_2_2, "48_2_2", 48000u, 10000u, 100u, 10000u, false, 4u, 65u),
    HR(AM_PRESET_48_3_2, "48_3_2", 48000u, 7500u, 90u, 7500u, false, 4u, 50u),
    HR(AM_PRESET_48_4_2, "48_4_2", 48000u, 10000u, 120u, 10000u, false, 4u, 65u),
    HR(AM_PRESET_48_5_2, "48_5_2", 48000u, 7500u, 117u, 7500u, false, 4u, 50u),
    HR(AM_PRESET_48_6_2, "48_6_2", 48000u, 10000u, 155u, 10000u, false, 4u, 65u),
};

const am_preset_t *am_preset_get(am_preset_id_t id)
{
    if ((unsigned)id >= (unsigned)AM_PRESET_COUNT) {
        return NULL;
    }
    return &presets[id];
}

const am_preset_t *am_preset_find(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < AM_PRESET_COUNT; i++) {
        if (strcmp(presets[i].name, name) == 0) {
            return &presets[i];
        }
    }
    return NULL;
}

uint32_t am_preset_bitrate_bps(const am_preset_t *p)
{
    if (p == NULL || p->sdu_interval_us == 0) {
        return 0;
    }
    return (uint32_t)(((uint64_t)p->octets_per_frame * 8u * 1000000u) / p->sdu_interval_us);
}

am_pbp_quality_t am_preset_pbp_quality(const am_preset_t *p)
{
    if (p == NULL) {
        return AM_PBP_QUALITY_NONE;
    }
    if (p->sampling_hz == 48000u) {
        return AM_PBP_QUALITY_HQ;
    }
    /* SQ = settings mandatory for a Broadcast Sink in BAP Table 6.4: 16_2_1/2, 24_2_1/2. */
    if ((p->sampling_hz == 16000u || p->sampling_hz == 24000u) && p->frame_duration_us == 10000u) {
        return AM_PBP_QUALITY_SQ;
    }
    return AM_PBP_QUALITY_NONE;
}
