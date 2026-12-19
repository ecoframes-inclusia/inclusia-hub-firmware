/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * The load governor (ADR-0028 point 6; docs/multicast.md "The load governor", "Transients and recovery"): the pure
 * part, host-tested (test/test_mcast_sound.c). Each second (50 cycles of 20 ms) it averages the sender's whole cycle
 * work (encoders, sends, direct copies) and calls the second short when the average is above the margin (70 % of 20 ms
 * by default) or 3 or more cycles took longer than 20 ms. After 2 short seconds in a row (outside a hold) a short
 * second takes one lever, in this order: the quality steps (ADR-0025), a hand-off to the laptop encoder (ADR-0023),
 * shedding ONE stream (after 3 seconds above the margin in a row; the one with the fewest listeners, never a broadcast
 * with listeners, never the only stream with sound), and, with nothing left to shed, the frame shedding of the overload
 * guard. A hold (a stream woke, left its leader or came back; a new plan) pulls no lever. A shed stream comes back by
 * itself after 5 calm seconds 15 points under the margin, one at a time; since 2026-10-09 (docs/multicast.md "Sixteen
 * channels: what an encode costs, where it runs, when a stream comes back"), once its own cost is known, after 5
 * seconds in a row in which the load predicted with it back (mcast_cost_back_pct) stays 5 points under the margin.
 * net_mcast.c pulls the levers.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MCAST_GOV_WINDOW   50u     /* cycles: 1 s */
#define MCAST_GOV_TRIP     3u      /* cycles over 20 ms in a window that make it short whatever the average */
#define MCAST_GOV_BUDGET_US 20000u /* one frame */
#define MCAST_GOV_LINE_CAP 200
/* Transients and recovery (2026-10-09) */
#define MCAST_GOV_ACT_RUN     2u   /* short seconds in a row (outside a hold) before any lever */
#define MCAST_GOV_SHED_RUN    3u   /* seconds above the margin in a row (outside a hold) before a stream is shed */
#define MCAST_GOV_HOLD_WAKE_S 3u   /* seconds without levers after a stream wakes, leaves its leader or comes back */
#define MCAST_GOV_HOLD_PLAN_S 5u   /* ... after a new plan starts */
#define MCAST_GOV_HOLD_CAP_S  8u   /* seconds above the margin in a row that end a hold */
#define MCAST_GOV_BACK_BELOW  15u  /* a shed stream comes back once the load stays this many points under the margin */
#define MCAST_GOV_BACK_S      5u   /* ... for this many seconds in a row (doubled after a quick re-shed) */
#define MCAST_GOV_BACK_MAX_S  300u
#define MCAST_GOV_RESHED_S    60u  /* a stream shed within this many seconds of a return doubles the wait */
#define MCAST_GOV_BACK_GAP    5u   /* (2026-10-09) ... or once the load predicted with it back stays this many points
                                      under the margin (a shed needs 3 s above the margin: the hysteresis) */

typedef enum {
    MCAST_GOV_NONE = 0,  /* not short */
    MCAST_GOV_STEP,      /* one quality step down */
    MCAST_GOV_LAPTOP,    /* hand one hub stream to the laptop's stand-by encoder */
    MCAST_GOV_SHED,      /* shed one stream: not sent until the load falls or the next plan */
    MCAST_GOV_FRAMES,    /* nothing left: skip frames a whole frame behind (the overload guard's shedding) */
    MCAST_GOV_WAIT,      /* short, but a transient or a hold: nothing pulled yet */
} mcast_gov_lever_t;

typedef struct {
    uint8_t margin_pct;     /* the average cycle may fill this much of 20 ms */
    uint32_t cycles, over;  /* this window */
    uint64_t sum_us;
    uint8_t load_pct;       /* the last window: average work / 20 ms, in % (255 at most) */
    bool short_;            /* the last window was short */
    uint32_t shorts;        /* short windows since the start */
    uint32_t sheds;         /* streams shed since the start */
    /* Transients and recovery (2026-10-09) */
    bool over_;             /* the last window's average was above the margin */
    bool held;              /* the last window was in a hold: no lever */
    uint8_t hold;           /* windows of hold left */
    uint16_t run;           /* short windows in a row outside a hold */
    uint16_t over_run;      /* windows above the margin in a row outside a hold */
    uint16_t over_all;      /* windows above the margin in a row, holds included (ends a hold at HOLD_CAP) */
    uint16_t calm;          /* windows in a row not short and at least BACK_BELOW points under the margin */
    uint16_t back_s;        /* the calm windows a shed stream waits for now */
    uint32_t since_back;    /* windows since the last return (saturating) */
    uint32_t returns;       /* shed streams sent again by the governor itself */
    /* The return by cost (2026-10-09) */
    bool predicted;         /* this window has a prediction (mcast_gov_back_predict): the return counts fit, not calm */
    bool predicted_prev;    /* ... and so had the window before */
    uint16_t fit;           /* windows in a row with a prediction, not short and BACK_GAP points under the margin */
    uint8_t back_pct;       /* the last prediction (load % with the shed stream back) */
} mcast_gov_t;

/* A stream as the shed choice sees it. */
typedef struct {
    bool candidate;         /* sent by the hub's own encoder now (not asleep, not a follower, no followers) */
    bool broadcast;         /* streams 1..4 */
    uint16_t listeners;     /* direct copies of it */
    bool sound;             /* sent with sound of its own (status active: the hub's or the laptop's encoder) */
} mcast_gov_stream_t;

/* A stream as the return choice sees it. */
typedef struct {
    bool shed;              /* not sent: shed by the governor */
    uint16_t listeners;     /* its direct copies when it was shed */
} mcast_gov_back_t;

/** margin_pct 0 = 70; at most 100. */
void mcast_gov_init(mcast_gov_t *g, uint8_t margin_pct);

/** One cycle's whole work (us, wall clock). True at the end of a window: load_pct, short_ and the runs are new. */
bool mcast_gov_cycle(mcast_gov_t *g, uint32_t work_us);

/** A hold of at least `seconds` windows from this one: no lever, the runs do not count (a wake, a return). */
void mcast_gov_hold(mcast_gov_t *g, uint8_t seconds);

/** A new plan: a hold of MCAST_GOV_HOLD_PLAN_S, the runs from zero, the return wait back to MCAST_GOV_BACK_S. */
void mcast_gov_plan(mcast_gov_t *g);

/** The last window was short and long enough for a lever (the quality step and the laptop first). */
bool mcast_gov_may_act(const mcast_gov_t *g);

/** The lever of the last window: the first one available, in the governor's order; WAIT for a transient or a hold,
 *  NONE when it was not short. can_shed: mcast_gov_pick() found a stream. */
mcast_gov_lever_t mcast_gov_decide(const mcast_gov_t *g, bool can_step, bool can_laptop, bool can_shed);

/** The stream to shed: none unless over_margin; of the candidates, never a broadcast with a listener, never the only
 *  stream with sound, the fewest listeners, then the highest number (phone-only streams are planned last). -1 = none. */
int mcast_gov_pick(const mcast_gov_stream_t *s, int n, bool over_margin);

/** A stream was shed: counted; shed within MCAST_GOV_RESHED_S of a return, the return wait doubles. */
void mcast_gov_shed_done(mcast_gov_t *g);

/** The window just ended (mcast_gov_cycle returned true): the load predicted with the shed stream that would come back
 *  (mcast_cost_back_pct, in %). The return then counts the windows in a row that are not short and predicted at least
 *  MCAST_GOV_BACK_GAP points under the margin (fit) instead of the calm ones; a window without a prediction counts
 *  calm again. */
void mcast_gov_back_predict(mcast_gov_t *g, unsigned pct);

/** A shed stream may come back now: calm (with a prediction: fit) for back_s windows and no hold. */
bool mcast_gov_may_return(const mcast_gov_t *g);

/** The shed stream to send again: the most listeners when it was shed, then the lowest number. -1 = none. */
int mcast_gov_pick_return(const mcast_gov_back_t *s, int n);

/** A shed stream was sent again by the governor: counted, the calm count from zero, a hold for its first frames. */
void mcast_gov_returned(mcast_gov_t *g);

/** The lever's name for the log ("quality step", "laptop", "shed one stream", "shed frames", "wait", "none"). */
const char *mcast_gov_lever_name(mcast_gov_lever_t lever);
