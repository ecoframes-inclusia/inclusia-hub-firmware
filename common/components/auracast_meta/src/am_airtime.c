/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
#include "am_airtime.h"

#define AM_T_IFS_US     150u
#define AM_MIC_OCTETS   4u
#define AM_OVERHEAD_2M  11u /* preamble 2 + access address 4 + header 2 + CRC 3 */
#define AM_OVERHEAD_1M  10u /* preamble 1 + access address 4 + header 2 + CRC 3 */

uint32_t am_bis_subevent_us(uint16_t octets, am_phy_t phy, bool encrypted)
{
    uint32_t n = (uint32_t)octets + (encrypted ? AM_MIC_OCTETS : 0u);
    if (phy == AM_PHY_1M) {
        return (n + AM_OVERHEAD_1M) * 8u + AM_T_IFS_US;
    }
    return (n + AM_OVERHEAD_2M) * 4u + AM_T_IFS_US;
}

uint32_t am_bis_airtime_us(uint16_t octets, uint8_t rtn, am_phy_t phy, bool encrypted)
{
    return ((uint32_t)rtn + 1u) * am_bis_subevent_us(octets, phy, encrypted);
}

uint32_t am_airtime_total_us(const am_bis_load_t *bis, size_t n, am_phy_t phy, bool encrypted)
{
    uint32_t total = 0;
    for (size_t i = 0; bis != NULL && i < n; i++) {
        total += am_bis_airtime_us(bis[i].octets, bis[i].rtn, phy, encrypted);
    }
    return total;
}

float am_airtime_percent(const am_bis_load_t *bis, size_t n, uint32_t iso_interval_us, am_phy_t phy,
                         bool encrypted)
{
    if (iso_interval_us == 0) {
        return 0.0f;
    }
    return 100.0f * (float)am_airtime_total_us(bis, n, phy, encrypted) / (float)iso_interval_us;
}

float am_preset_airtime_percent(const am_preset_t *p, unsigned num_bis, am_phy_t phy, bool encrypted)
{
    if (p == NULL || p->sdu_interval_us == 0) {
        return 0.0f;
    }
    uint32_t one = am_bis_airtime_us(p->octets_per_frame, p->rtn, phy, encrypted);
    return 100.0f * (float)(one * num_bis) / (float)p->sdu_interval_us;
}
