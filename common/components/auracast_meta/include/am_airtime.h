/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * am_airtime — radio airtime model for BIS broadcasting (feasibility study p.9).
 *
 *   LE 2M:  t_BIS = (RTN + 1) * ((N_octets + 11) * 4 us + 150 us)
 *   LE 1M:  t_BIS = (RTN + 1) * ((N_octets + 10) * 8 us + 150 us)
 *
 * N_octets is the SDU payload (+4 MIC octets when the broadcast is encrypted).
 * The result is compared with the ISO interval (10 ms for the 10 ms presets).
 * The model reproduces the Bluetooth SIG "How to build an Auracast transmitter" figures
 * (24_2_1 = 13.0 %, 48_2_1 = 29.7 %). It ignores advertising and inter-BIG gaps, so real
 * schedules need some headroom above the computed number.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "am_presets.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AM_PHY_1M = 1,
    AM_PHY_2M = 2,
} am_phy_t;

/** One BIS in an airtime calculation. */
typedef struct {
    uint16_t octets; /* SDU payload octets per ISO interval */
    uint8_t rtn;     /* retransmission number */
} am_bis_load_t;

/** Air time of one (re)transmission sub-event including the 150 us spacing. */
uint32_t am_bis_subevent_us(uint16_t octets, am_phy_t phy, bool encrypted);

/** Air time of one BIS per ISO interval: (RTN + 1) sub-events. */
uint32_t am_bis_airtime_us(uint16_t octets, uint8_t rtn, am_phy_t phy, bool encrypted);

/** Sum of am_bis_airtime_us() over n BIS. */
uint32_t am_airtime_total_us(const am_bis_load_t *bis, size_t n, am_phy_t phy, bool encrypted);

/** Share of the ISO interval used by n BIS, in percent. */
float am_airtime_percent(const am_bis_load_t *bis, size_t n, uint32_t iso_interval_us, am_phy_t phy,
                         bool encrypted);

/** Share used by num_bis identical BIS of a preset (preset RTN, ISO interval = SDU interval). */
float am_preset_airtime_percent(const am_preset_t *p, unsigned num_bis, am_phy_t phy, bool encrypted);

#ifdef __cplusplus
}
#endif
