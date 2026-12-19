/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * What the hub's encodes cost and where they run (docs/multicast.md "Sixteen channels: what an encode costs, where it
 * runs, when a stream comes back"): the pure part, host-tested (test/test_mcast_cost.c). net_mcast.c times each Opus
 * encode on its core and the rest of the 20 ms cycle; from those this keeps
 *   - a per-encode cost per core (core 1: the sender task, core 0: the helper mcast_enc0), at 128 kbit/s-equivalent,
 *     rising at once to a higher second and falling slowly (1/8 of the way per second);
 *   - each stream's own encode cost (core-1 equivalent, smoothed), kept while the stream is shed;
 *   - the cycle without the encodes (sends, direct copies, the sound checks) and one stream's sends (its multicast,
 *     double send and direct copies).
 * With them it splits each frame's encodes between the cores (the shortest cycle, core 1 first on a tie; with a margin
 * set, 2026-10-10: core 1 alone while it fits, core 0 only as overflow), predicts the cycle with a shed stream back
 * (the governor's return) and the cycle of a plan with every hub stream sounding (the plan-time fit). Nothing is
 * predicted before the first encode with sound since the start was measured.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MCAST_COST_STREAMS    16u    /* = MCAST_LIVE_STREAMS (net_mcast.c checks) */
#define MCAST_COST_WINDOW     50u    /* cycles: 1 s, the governor's window */
#define MCAST_COST_BUDGET_US  20000u /* one frame */
#define MCAST_COST_HANDOFF_US 100u   /* a core-0 job: the kick, the helper's wake-up, the sender's wake-up */
#define MCAST_COST_FALL_DIV   8u     /* an estimate falls 1/8 of the way to a lower second; a higher one counts at once */
#define MCAST_COST_CORE0_PRIOR_PCT 150u /* core 0 until measured: 1.5 x core 1 (bench test 1, 2026-10-06: 3.2 / 2.0 ms) */
#define MCAST_COST_GUESS_US   2000u  /* core 1 before anything was measured, for the split only (only ratios matter) */
#define MCAST_COST_CORE0_LIMIT_US 14000u /* (core16b) a core-0 job only when its worst case stays within this (70 % of
                                            20 ms: the rest is the margin against its 20 ms deadline) */
#define MCAST_COST_GAIN_US    1000u  /* ... and only when it shortens the cycle by at least this much */
#define MCAST_COST_MAX0_PCT   133u   /* core 0's worst case until measured: 4/3 of its average */
#define MCAST_COST_PEAK_LIMIT_US 18000u /* (core1first) core 1 alone: its worst cycle of the last seconds within 90 % of
                                           20 ms (the governor trips at 3 cycles over 20 ms in a second) */
#define MCAST_COST_PEAK_PCT   133u   /* core 1's worst cycle until measured: 4/3 of its average */
#define MCAST_COST_REST0_S    10u    /* (core1first) a late core-0 job: no core-0 job for this many seconds, doubled for
                                        each late job in a row ... */
#define MCAST_COST_REST0_MAX_S 320u  /* ... up to this */
#define MCAST_COST_CALM0_S    300u   /* 5 minutes without a late job: the next rest starts at 10 s again */
#define MCAST_COST_LINE_CAP   256

typedef struct {
    bool split;              /* split each frame's encodes by cost (CONFIG_HUB_MCAST_ENC_SPLIT); off: the first max1 on
                                core 1, the rest on core 0, as before 2026-10-09 */
    uint32_t c1_us;          /* per encode on core 1, 128 kbit/s-equivalent (0 = not measured yet) */
    uint32_t c0_us;          /* ... on core 0 (0 = not measured yet: the prior, 1.5 x core 1) */
    uint32_t c0max_us;       /* core 0's worst encode per second, smoothed the same way (0 = not measured yet) */
    uint32_t other_us;       /* the cycle without the encodes: sends, copies, sound checks (0 = not measured yet) */
    uint32_t send_us;        /* one stream's sends in a cycle (0 = not measured yet) */
    uint32_t stream_us[MCAST_COST_STREAMS]; /* each stream's own encode, core-1 equivalent at 128 (0 = never) */
    uint8_t enc_now;         /* the last window: encodes per cycle (mean, rounded up) */
    uint8_t sent_now;        /* the last window: streams sent per cycle (mean, rounded up) */
    uint32_t late0;          /* core-0 jobs that missed their cycle, since the start */
    /* core 1 first (2026-10-10, mcast_cost_rule): */
    uint32_t margin_us;      /* the governor's margin in us (0 = no rule: the shortest cycle, as before) */
    uint8_t max1;            /* CONFIG_HUB_MCAST_ENC_CORE1_MAX, for the cost line */
    uint32_t c1peak_us;      /* core 1's worst cycle per encode (the mean of a cycle's core-1 encodes), smoothed */
    uint32_t other_peak_us;  /* the worst rest of a cycle, smoothed the same way */
    uint16_t kbps;           /* the last encode's bitrate (the cost line) */
    uint16_t rest0_s;        /* seconds left without core-0 jobs after a late one */
    uint16_t calm0_s;        /* seconds since the last late core-0 job (MCAST_COST_CALM0_S at most) */
    uint8_t late_run;        /* late jobs without 5 calm minutes between them (the rest doubles) */
    uint8_t c0_cycles;       /* the last window: cycles with a core-0 job */
    /* this window */
    uint64_t sum1, sum0, sum_other, sum_send;
    uint32_t n1, n0, n_send, cycles, enc_sum, sent_sum;
    uint32_t max0;           /* core 0's worst encode this window (128-equivalent) */
    uint32_t max1c, max_other; /* the worst cycle per core-1 encode and the worst rest this window */
    uint8_t win_c0;          /* cycles with a core-0 job this window */
    /* this cycle */
    uint32_t cyc_sum1, cyc_n1;
    bool cyc0;
} mcast_cost_t;

/** Set up: no costs known; split = choose the split by cost. */
void mcast_cost_init(mcast_cost_t *c, bool split);

/** Core 1 first (2026-10-10, docs/multicast.md "Core 1 first"): with split, every encode stays on core 1 while its
 *  cycle fits the governor's margin_pct (the per-encode cost and the rest of the recent seconds, which rise at once and
 *  fall slowly) and core 1's worst cycle stays within MCAST_COST_PEAK_LIMIT_US; above that core 0 takes the fewest
 *  encodes that make it fit (overflow), else the shortest cycle as before. margin_pct 0: the shortest cycle always.
 *  max1 = CONFIG_HUB_MCAST_ENC_CORE1_MAX, for the cost line. */
void mcast_cost_rule(mcast_cost_t *c, unsigned margin_pct, uint8_t max1);

/** us at kbps -> 128 kbit/s-equivalent, and back (CELT's cost grows slowly with the bitrate: 64 kbit/s = 0.83, 96 =
 *  0.915 of 128, the PC's libopus 1.5.2 ratio at complexity 2). */
uint32_t mcast_cost_to128(uint32_t us, uint16_t kbps);
uint32_t mcast_cost_at(uint32_t us128, uint16_t kbps);

/** One encode of stream (0-based) on core (0 or 1) that took us at kbps. */
void mcast_cost_encode(mcast_cost_t *c, int stream, int core, uint32_t us, uint16_t kbps);

/** One stream's sends of one frame (its multicast packet, the double send, its direct copies) took us. */
void mcast_cost_send(mcast_cost_t *c, uint32_t us);

/** A core-0 job of k encodes at kbps missed its cycle: core 0 counts as at least 20 ms / k per encode from now, and
 *  (2026-10-10) rests: no core-0 job for 10 s, doubling with each late job up to 320 s (5 calm minutes start it at
 *  10 s again), unless core 1's cap leaves no choice. */
void mcast_cost_late0(mcast_cost_t *c, uint8_t k, uint16_t kbps);

/** One cycle: its time without the encodes (us), the encodes and the streams sent in it. True at the end of a window
 *  (the estimates are new). */
bool mcast_cost_cycle(mcast_cost_t *c, uint32_t other_us, uint8_t encodes, uint8_t sent);

/** Costs measured (core 1 and the rest of the cycle): the predictions below return them, else 0 / -1. */
bool mcast_cost_known(const mcast_cost_t *c);

/** Core 1's and core 0's per-encode cost at kbps (us; core 0 the prior while unmeasured, core 1 a guess), and core
 *  0's worst encode (4/3 of its average until measured). */
uint32_t mcast_cost_core1(const mcast_cost_t *c, uint16_t kbps);
uint32_t mcast_cost_core0(const mcast_cost_t *c, uint16_t kbps);
uint32_t mcast_cost_core0_max(const mcast_cost_t *c, uint16_t kbps);

/** How many of a frame's n encodes go to core 0: at most max0 (the encodes the helper can take, 0 = none, 255 = any),
 *  core 1 takes at most max1 and at least one. With a margin (mcast_cost_rule): none while core 1 alone fits, else the
 *  fewest that make the cycle fit; when nothing fits, and without a margin: the shortest cycle, the fewest on core 0
 *  on a tie. A core-0 job only when core 0's worst case for it stays within MCAST_COST_CORE0_LIMIT_US, core 0 is not
 *  resting after a late job, and (shortest-cycle rule) it shortens the cycle by at least MCAST_COST_GAIN_US (unless
 *  core 1's cap leaves no choice): a late job loses its frames, a long cycle on core 1 only delays them. */
uint8_t mcast_cost_split(const mcast_cost_t *c, uint8_t n, uint8_t max1, uint8_t max0, uint16_t kbps);

/** Core 1 alone with n encodes at kbps: the cycle predicted from the recent seconds (rest + n x per-encode cost) and
 *  its worst case (worst rest + n x worst per encode), us. */
uint32_t mcast_cost_alone_us(const mcast_cost_t *c, uint8_t n, uint16_t kbps);
uint32_t mcast_cost_alone_peak_us(const mcast_cost_t *c, uint8_t n, uint16_t kbps);

/** The encodes' part of the cycle (us) for n encodes split as above; extra_us128 > 0: one more encode of that cost
 *  (core-1 equivalent at 128), the frame's encodes then costing their mean. */
uint32_t mcast_cost_span(const mcast_cost_t *c, uint8_t n, uint8_t max1, uint8_t max0, uint16_t kbps,
                         uint32_t extra_us128);

/** The load in % of 20 ms predicted with shed stream `stream` sent again: the measured load (load_us, the last window's
 *  average cycle) plus what its encode adds to the split cycle plus one stream's sends (send_us; not measured yet: the
 *  rest of the cycle per stream sent, on the safe side); -1 when the costs or the stream's own cost are not known. n = the hub's encodes per cycle now (enc_now), max1 / max0 as for the split. */
int mcast_cost_back_pct(const mcast_cost_t *c, uint32_t load_us, int stream, uint8_t max1, uint8_t max0,
                        uint16_t kbps);

/** (2026-10-26, the fallback's return) The same with the stream's encode added to core 1 alone, no split: the measured
 *  load plus the dearer of its own encode and core 1's per-encode cost at kbps plus one stream's sends. On
 *  the bench with the S31 TDM path core 0 is busy with the audio task, so a return that counted on core 0 came in
 *  about 20 points over its prediction (bench-47: "with it about 52 %", then 73 %). -1 while the costs are not known. */
int mcast_cost_alone_add_pct(const mcast_cost_t *c, uint32_t load_us, int stream, uint16_t kbps);

/** The cycle (us) of a plan whose n hub streams all sound: the rest of the cycle plus their split encodes; 0 when the
 *  costs are not known. */
uint32_t mcast_cost_plan_us(const mcast_cost_t *c, uint8_t n, uint8_t max1, uint8_t max0, uint16_t kbps);

/** The "cost:" line after the stats line: "c1 2300 c0 3400 (max 4100) us/enc 128k, rest 900 send 120 us, enc 3 sent
 *  4/cycle, late0 0" (a "?" after c0: the prior, not measured), or "not measured yet". With a margin, the choice for
 *  the last second's encodes at the last bitrate follows: ", core 1 first: 4 alone 12.4 ms (worst 15.0) fits 14.0/18.0:
 *  0 to core 0, core 0 in 0/50 cycles" or "... alone 14.1 ms (worst 16.9) over 14.0/18.0: 1 to core 0, core 0 in
 *  50/50 cycles", and ", core 0 resting 30 s" after a late job. */
int mcast_cost_line(const mcast_cost_t *c, char *out, size_t cap);
