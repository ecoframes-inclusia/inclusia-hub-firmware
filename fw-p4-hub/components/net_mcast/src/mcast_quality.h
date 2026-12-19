/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The phone streams' quality (ADR-0025; docs/multicast.md "Film audio plan: sixteen streams, quality steps, airtime
 * guard"): the pure part, host-tested (test/test_mcast_quality.c). net_mcast.c counts the streams, sets the encoders'
 * bitrate and sheds frames.
 *
 * Per plan (the start, and a profile that changes the streams sent, K, [multicast] quality or double_send: between
 * films): the step of ADR-0025's table for the streams the hub encodes (or the forced quality), then the airtime guard
 * (net_proto's np_quality_plan: single send first, then the higher bitrate one step down). During a film the overload
 * guard lowers the hub's step one step per overloaded second (3 cycles over 20 ms in 50) down to 64 kbit/s; at 64 an
 * overloaded sender sheds the frames it is behind on rather than encode back to back. A plan with the same inputs
 * keeps the lowered step (the same load); another plan starts from its own step.
 *
 * The encoder card's streams (ADR-0035) are a third count: in np_quality_plan they are the laptop's class (the same
 * 128 kbit/s auto step, the same airtime), here they are counted and named apart, with their own bitrate for the card.
 * The access points' multicast rate (2026-10-25, docs/multicast.md "The access points' multicast rate") is a plan
 * input: the estimate and the guard at that rate.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_proto.h"

#define MCAST_QUALITY_WINDOW  50u   /* cycles of the overload check: 1 s */
#define MCAST_QUALITY_TRIP    3u    /* cycles over 20 ms in a window that lower the step (= the laptop hand-off's) */
#define MCAST_QUALITY_LOG_CAP 224

typedef struct {
    bool steps;                 /* the quality steps are on (CONFIG_HUB_MCAST_QUALITY_STEPS) */
    uint16_t build_kbps;        /* without them: the build's fixed bitrate (CONFIG_HUB_MCAST_BITRATE / 1000) */
    uint16_t limit_permille;    /* the airtime guard's limit */
    bool have;                  /* a plan was made */
    np_quality_in_t in;         /* the plan's inputs (laptop_streams: the laptop's and the card's) */
    uint8_t laptop, card;       /* the plan's streams from the laptop and from the encoder card */
    uint8_t rate_mbps;          /* the access points' multicast rate for the next plan (np_air_rate_ok) */
    np_quality_t q;             /* np_quality_plan() of them (steps on), or the build's rate (steps off) */
    uint16_t kbps;              /* the hub encoders' bitrate now */
    uint8_t reason;             /* np_quality_reason_t of kbps */
    uint8_t overload_steps;     /* steps the overload guard lowered since the plan */
    uint32_t cycles, over;      /* this window */
    bool overloaded;            /* the last window was overloaded */
    bool shedding;              /* ... with nothing left to lower: shed (mcast_quality_shed) */
} mcast_quality_t;

/** Set up: steps on or off, the build's bitrate (kbit/s), the airtime limit in per mille (0 = NP_AIRTIME_LIMIT_DEFAULT).
 *  No plan yet: kbps = the table's step for 0 streams (steps on) or the build's. */
void mcast_quality_init(mcast_quality_t *q, bool steps, uint16_t build_kbps, uint16_t limit_permille);

/** The plan: streams the hub encodes and streams from the laptop (sent now, quiet ones included), the profile's
 *  double_send and quality (0 auto, 64 / 96 / 128; another value counts as auto). The same inputs as the plan in force
 *  change nothing (the overload guard's step stays); other inputs start from the plan's own step. Returns true when the
 *  inputs changed (a new plan). */
bool mcast_quality_plan(mcast_quality_t *q, uint8_t hub, uint8_t laptop, bool double_send, uint16_t quality_kbps);

/** The same with the encoder card's streams (sent now from the card): in the guard as laptop streams, counted apart.
 *  mcast_quality_plan() is this with card 0. */
bool mcast_quality_plan_card(mcast_quality_t *q, uint8_t hub, uint8_t laptop, uint8_t card, bool double_send,
                             uint16_t quality_kbps);

/** The access points' multicast rate in Mbit/s (np_air_rate_ok; 0 = NP_AIR_RATE_DEFAULT_MBPS) for the next plan: a
 *  changed rate makes the next mcast_quality_plan a new plan. False (nothing changed) for a rate np_air_rate_ok
 *  refuses. */
bool mcast_quality_set_rate(mcast_quality_t *q, unsigned rate_mbps);

/** One 20 ms cycle of the hub's encoders: over = its work took longer than 20 ms. Once per window: an overloaded window
 *  lowers the hub's bitrate one step (steps on, above 64 kbit/s; reason cpu). Returns true when it lowered it. */
bool mcast_quality_cycle(mcast_quality_t *q, bool over);

/** One step down now (128 -> 96 -> 64, reason cpu, overload_steps + 1), for the load governor (ADR-0028). False when
 *  nothing is left to lower (64 kbit/s, or no steps). */
bool mcast_quality_lower(mcast_quality_t *q);

/** The load governor's last lever: shed (or stop shedding) the frames the sender is behind on (mcast_quality_shed). */
void mcast_quality_set_shed(mcast_quality_t *q, bool shed);

/** The sender should shed the frames it is behind on: the last window was overloaded and nothing was left to lower
 *  (at 64 kbit/s already when it began, or no steps); a window that lowered the step does not shed. */
bool mcast_quality_shed(const mcast_quality_t *q);

/** The multicast double send in force: the profile's, unless the airtime guard sends each packet once. */
bool mcast_quality_double_send(const mcast_quality_t *q, bool profile_double_send);

/** The bitrate the laptop's streams should have (kbit/s; 0 without laptop streams). */
uint16_t mcast_quality_laptop_kbps(const mcast_quality_t *q);

/** The bitrate asked of the encoder card (kbit/s; 0 without card streams in the plan): the laptop class's after the
 *  guard. */
uint16_t mcast_quality_card_kbps(const mcast_quality_t *q);

/** The log line of the plan in force, e.g. "4 by the hub, 0 by the laptop: 128 kbit/s (cpu), double send, airtime
 *  26.2 % (limit 30 %)", with ", 16 by the encoder card" after the laptop's count, "single send (airtime guard)",
 *  ", multicast 24 Mbit/s" in the brackets (a rate other than 6), ", laptop 64 kbit/s", ", encoder card 128 kbit/s",
 *  ", OVER the airtime limit" and ", lowered 1 step (overload)" as they apply. */
void mcast_quality_line(const mcast_quality_t *q, char *out, size_t cap);
