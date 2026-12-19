/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The film audio plan's quality (ADR-0025): the Opus bitrate steps by the number of streams the hub encodes, and the
 * airtime guard for multicast at the basic rate. Rules: docs/multicast.md "Film audio plan: sixteen streams, quality
 * steps, airtime guard". Pure and deterministic: the hub, mcastsim and the player's tools must agree (vectors key plan).
 */
#include "net_proto.h"

#include <string.h>

/* 802.11 OFDM at the 6 Mbit/s basic rate (or the access points' multicast rate: 4 x Mbit/s data bits a symbol). */
#define AIR_PREAMBLE_US 20u  /* PLCP preamble + SIGNAL */
#define AIR_SYMBOL_US   4u
#define AIR_SERVICE_BITS 22u /* SERVICE (16) + tail (6) */
#define AIR_DIFS_US     34u
#define AIR_BACKOFF_US  68u  /* CWmin 15 slots of 9 us, half on average (67.5, up) */
#define AIR_HDR_BYTES   76u  /* 802.11 header 24 + LLC/SNAP 8 + IPv4 20 + UDP 8 + RTP 12 + FCS 4 */

uint16_t np_quality_auto_kbps(unsigned hub_encoded)
{
    if (hub_encoded <= NP_QUALITY_HIGH_MAX) {
        return NP_QUALITY_KBPS_HIGH;
    }
    return hub_encoded <= NP_QUALITY_MID_MAX ? NP_QUALITY_KBPS_MID : NP_QUALITY_KBPS_LOW;
}

bool np_quality_kbps_ok(unsigned kbps)
{
    return kbps == NP_QUALITY_KBPS_HIGH || kbps == NP_QUALITY_KBPS_MID || kbps == NP_QUALITY_KBPS_LOW;
}

uint16_t np_quality_step_down(unsigned kbps)
{
    if (kbps > NP_QUALITY_KBPS_MID) {
        return NP_QUALITY_KBPS_MID;
    }
    if (kbps > NP_QUALITY_KBPS_LOW) {
        return NP_QUALITY_KBPS_LOW;
    }
    return (uint16_t)kbps;
}

bool np_air_rate_ok(unsigned mbps)
{
    switch (mbps) {
        case 6: case 9: case 12: case 18: case 24: case 36: case 48: case 54:
            return true;
        default:
            return false;
    }
}

uint32_t np_airtime_packet_us_at(unsigned kbps, unsigned rate_mbps)
{
    if (rate_mbps == 0) {
        rate_mbps = NP_AIR_RATE_DEFAULT_MBPS;
    }
    if (kbps == 0 || kbps > NP_AIRTIME_KBPS_MAX || !np_air_rate_ok(rate_mbps)) {
        return 0;
    }
    const uint32_t payload = (kbps * 20u + 7u) / 8u; /* bytes of one 20 ms frame */
    const uint32_t bits = AIR_SERVICE_BITS + 8u * (payload + AIR_HDR_BYTES);
    const uint32_t symbol_bits = 4u * rate_mbps;     /* 24 at 6 Mbit/s */
    const uint32_t symbols = (bits + symbol_bits - 1u) / symbol_bits;
    return AIR_PREAMBLE_US + symbols * AIR_SYMBOL_US + AIR_DIFS_US + AIR_BACKOFF_US;
}

uint32_t np_airtime_packet_us(unsigned kbps)
{
    return np_airtime_packet_us_at(kbps, NP_AIR_RATE_DEFAULT_MBPS);
}

static uint32_t air_us(unsigned hub_streams, unsigned hub_kbps, unsigned laptop_streams, unsigned laptop_kbps,
                       unsigned sends, unsigned rate_mbps)
{
    return sends * (hub_streams * np_airtime_packet_us_at(hub_kbps, rate_mbps) +
                    laptop_streams * np_airtime_packet_us_at(laptop_kbps, rate_mbps));
}

static uint16_t permille(uint32_t us)
{
    const uint32_t p = (us + NP_AIRTIME_CYCLE_US / 2000u) / (NP_AIRTIME_CYCLE_US / 1000u);
    return (uint16_t)(p > 65535u ? 65535u : p);
}

uint16_t np_airtime_permille(unsigned hub_streams, unsigned hub_kbps, unsigned laptop_streams, unsigned laptop_kbps,
                             unsigned sends)
{
    return permille(air_us(hub_streams, hub_kbps, laptop_streams, laptop_kbps, sends, NP_AIR_RATE_DEFAULT_MBPS));
}

uint16_t np_airtime_permille_at(unsigned hub_streams, unsigned hub_kbps, unsigned laptop_streams, unsigned laptop_kbps,
                                unsigned sends, unsigned rate_mbps)
{
    return permille(air_us(hub_streams, hub_kbps, laptop_streams, laptop_kbps, sends, rate_mbps));
}

int np_quality_plan(const np_quality_in_t *in, np_quality_t *out)
{
    if (out == NULL) {
        return NP_ERR_INVALID;
    }
    memset(out, 0, sizeof *out);
    if (in == NULL || (unsigned)in->hub_streams + in->laptop_streams > NP_MAX_STREAMS ||
        (in->quality_kbps != NP_QUALITY_AUTO && !np_quality_kbps_ok(in->quality_kbps)) ||
        (in->air_rate_mbps != 0 && !np_air_rate_ok(in->air_rate_mbps)) || in->hub_stereo > in->hub_streams ||
        (in->stereo_cost_x10 != 0 &&
         (in->stereo_cost_x10 < NP_STEREO_COST_X10_MIN || in->stereo_cost_x10 > NP_STEREO_COST_X10_MAX))) {
        return NP_ERR_INVALID;
    }
    const bool forced = in->quality_kbps != NP_QUALITY_AUTO;
    const unsigned hs = in->hub_streams, ls = in->laptop_streams;
    /* ADR-0036: a stereo encode counts as stereo_cost_x10 / 10 mono ones in the table (not in the airtime) */
    out->stereo_cost_x10 = in->stereo_cost_x10 != 0 ? in->stereo_cost_x10 : (uint8_t)NP_STEREO_COST_X10_DEFAULT;
    out->hub_units_x10 = (uint16_t)np_encode_units_x10(hs - in->hub_stereo, in->hub_stereo, out->stereo_cost_x10);
    out->hub_step_kbps = forced ? in->quality_kbps : np_quality_auto_kbps((out->hub_units_x10 + 9u) / 10u);
    out->laptop_step_kbps = ls == 0 ? 0 : (forced ? in->quality_kbps : NP_QUALITY_LAPTOP_KBPS);
    out->limit_permille = in->limit_permille == 0 ? (uint16_t)NP_AIRTIME_LIMIT_DEFAULT : in->limit_permille;
    unsigned hk = out->hub_step_kbps, lk = out->laptop_step_kbps, sends = in->double_send ? 2u : 1u;
    const unsigned rate = in->air_rate_mbps;
    out->airtime_step_permille = np_airtime_permille_at(hs, hk, ls, lk, sends, rate);

    /* Compare in us (exact): above the limit = more than limit/1000 of the 20 ms cycle. */
    const uint32_t limit_us = (uint32_t)out->limit_permille * (NP_AIRTIME_CYCLE_US / 1000u);
    const bool guard = out->limit_permille < 1000u;
    if (guard && air_us(hs, hk, ls, lk, sends, rate) > limit_us && sends == 2u) {
        sends = 1u; /* lever 1: single send */
        out->single_send = true;
    }
    while (guard && air_us(hs, hk, ls, lk, sends, rate) > limit_us) {
        /* lever 2: the higher bitrate of those with streams one step down, equal ones together */
        const unsigned hmax = hs > 0 && hk > NP_QUALITY_KBPS_LOW ? hk : 0;
        const unsigned lmax = ls > 0 && lk > NP_QUALITY_KBPS_LOW ? lk : 0;
        const unsigned top = hmax > lmax ? hmax : lmax;
        if (top == 0) {
            out->over = true; /* lever 3: nothing left; nothing is dropped */
            break;
        }
        if (hmax == top) {
            hk = np_quality_step_down(hk);
        }
        if (lmax == top) {
            lk = np_quality_step_down(lk);
        }
    }
    out->hub_kbps = (uint16_t)hk;
    out->laptop_kbps = (uint16_t)lk;
    out->airtime_permille = np_airtime_permille_at(hs, hk, ls, lk, sends, rate);
    out->reason = hk < out->hub_step_kbps ? NP_QUALITY_REASON_AIRTIME
                  : forced                ? NP_QUALITY_REASON_FORCED
                                          : NP_QUALITY_REASON_CPU;
    return 0;
}

unsigned np_encode_units_x10(unsigned mono, unsigned stereo, unsigned cost_x10)
{
    return mono * 10u + stereo * (cost_x10 != 0 ? cost_x10 : NP_STEREO_COST_X10_DEFAULT);
}

const char *np_quality_reason_name(uint8_t reason)
{
    switch (reason) {
        case NP_QUALITY_REASON_BUILD:
            return "build";
        case NP_QUALITY_REASON_CPU:
            return "cpu";
        case NP_QUALITY_REASON_AIRTIME:
            return "airtime";
        case NP_QUALITY_REASON_FORCED:
            return "forced";
        default:
            return NULL;
    }
}
