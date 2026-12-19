/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_meter - the "inclusia" theme's segment meters (plan R7): 30 segments of 2 dB from -60 to 0 dBFS, green to -18, yellow
 * to -6, red above; the RMS lit, the peak dimmer, the held peak one bright segment. Ballistics live here, never in LVGL
 * animations; ui_meter_diff() says which segments changed, so a bar redraws only those. Plain data, no LVGL:
 * host-tested (test/test_ui_redesign.c). Private to hub_ui.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UI_METER_SEGS      30
#define UI_METER_SEG_LOW   21 /* segments 0..20: to -18 dBFS */
#define UI_METER_SEG_MID   27 /* segments 21..26: to -6 dBFS */
#define UI_METER_HOLD_MS   1500
#define UI_METER_FALL_DB_S 20.0f

/** How one segment looks. */
typedef enum {
    UI_SEG_TRACK = 0,
    UI_SEG_LOW,
    UI_SEG_MID,
    UI_SEG_HIGH,
    UI_SEG_LOW_PEAK, /* between the RMS and the peak: dimmer */
    UI_SEG_MID_PEAK,
    UI_SEG_HIGH_PEAK,
    UI_SEG_HOLD,
    UI_SEG_LOOKS
} ui_seg_look_t;

/** One bar as segment counts: rms and peak lit from the bottom; hold > 0: segment hold - 1 is the bright one. */
typedef struct {
    uint8_t rms, peak, hold;
} ui_meter_state_t;

/** The held peak of one bar. */
typedef struct {
    float hold_db;
    int64_t hold_ms; /* when it last rose */
    int64_t last_ms; /* the last update */
} ui_meter_hold_t;

/** What one bar shows when it is drawn more often than its readings come (ui_meter_follow()). */
typedef struct {
    float db;        /* what the bar shows; the scale's floor (-60) at the start */
    int64_t last_ms; /* the last update */
} ui_meter_follow_t;

/** The segments lit at `db` dBFS: 0 at -58 dB and below 1 segment's top... 30 at 0 dBFS and above. */
uint8_t ui_meter_segs(float db);

/** The held peak after a new reading: it rises at once, holds UI_METER_HOLD_MS, then falls UI_METER_FALL_DB_S.
 *  hold_db starts at -60 (ui_meter_hold_reset()). */
float ui_meter_hold(ui_meter_hold_t *h, float peak_db, int64_t now_ms);
void ui_meter_hold_reset(ui_meter_hold_t *h);

/** A bar that follows its readings: it rises at once to a higher one and falls at most UI_METER_FALL_DB_S (the hold's
 *  rate) towards a lower one, by the time since the last call, never past it. So a bar drawn between the hub's level
 *  frames (10 Hz, each the RMS and peak of one 5 ms block) comes down smoothly instead of jumping. Readings below the
 *  scale (-60 dBFS), NaN included, count as -60: they light nothing. Starts at -60 (ui_meter_follow_reset()). */
float ui_meter_follow(ui_meter_follow_t *f, float db, int64_t now_ms);
void ui_meter_follow_reset(ui_meter_follow_t *f);

/** How segment `seg` (0 = bottom) of a bar looks. */
ui_seg_look_t ui_meter_seg_look(const ui_meter_state_t *m, int seg);

/** The segments that look different between two states: true with [*lo, *hi] (0-based), false when none does. */
bool ui_meter_diff(const ui_meter_state_t *a, const ui_meter_state_t *b, int *lo, int *hi);

#ifdef __cplusplus
}
#endif
