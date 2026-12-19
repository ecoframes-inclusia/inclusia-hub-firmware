/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_meter - the segment meters' ballistics and looks (ui_meter.h).
 */
#include "ui_meter.h"

#define FLOOR_DB (-60.0f)

uint8_t ui_meter_segs(float db)
{
    if (!(db > FLOOR_DB)) { /* also NaN */
        return 0;
    }
    if (db >= 0.0f) {
        return UI_METER_SEGS;
    }
    return (uint8_t)((db - FLOOR_DB) / 2.0f);
}

void ui_meter_hold_reset(ui_meter_hold_t *h)
{
    h->hold_db = FLOOR_DB;
    h->hold_ms = 0;
    h->last_ms = 0;
}

float ui_meter_hold(ui_meter_hold_t *h, float peak_db, int64_t now_ms)
{
    if (peak_db >= h->hold_db) {
        h->hold_db = peak_db;
        h->hold_ms = now_ms;
    } else if (now_ms - h->hold_ms > UI_METER_HOLD_MS) {
        const int64_t since = h->last_ms > h->hold_ms + UI_METER_HOLD_MS ? h->last_ms : h->hold_ms + UI_METER_HOLD_MS;
        h->hold_db -= UI_METER_FALL_DB_S * (float)(now_ms - since) / 1000.0f;
        if (h->hold_db < peak_db) {
            h->hold_db = peak_db;
        }
        if (h->hold_db < FLOOR_DB) {
            h->hold_db = FLOOR_DB;
        }
    }
    h->last_ms = now_ms;
    return h->hold_db;
}

void ui_meter_follow_reset(ui_meter_follow_t *f)
{
    f->db = FLOOR_DB;
    f->last_ms = 0;
}

float ui_meter_follow(ui_meter_follow_t *f, float db, int64_t now_ms)
{
    const float target = db > FLOOR_DB ? db : FLOOR_DB; /* also NaN */
    if (target >= f->db) {
        f->db = target;
    } else {
        const int64_t dt = now_ms > f->last_ms ? now_ms - f->last_ms : 0;
        const float fallen = f->db - UI_METER_FALL_DB_S * (float)dt / 1000.0f;
        f->db = fallen > target ? fallen : target;
    }
    f->last_ms = now_ms;
    return f->db;
}

ui_seg_look_t ui_meter_seg_look(const ui_meter_state_t *m, int seg)
{
    if (m->hold > 0 && seg == m->hold - 1) {
        return UI_SEG_HOLD;
    }
    const int zone = seg < UI_METER_SEG_LOW ? 0 : seg < UI_METER_SEG_MID ? 1 : 2;
    if (seg < m->rms) {
        return (ui_seg_look_t)(UI_SEG_LOW + zone);
    }
    if (seg < m->peak) {
        return (ui_seg_look_t)(UI_SEG_LOW_PEAK + zone);
    }
    return UI_SEG_TRACK;
}

bool ui_meter_diff(const ui_meter_state_t *a, const ui_meter_state_t *b, int *lo, int *hi)
{
    int first = -1, last = -1;
    for (int s = 0; s < UI_METER_SEGS; s++) {
        if (ui_meter_seg_look(a, s) != ui_meter_seg_look(b, s)) {
            first = first < 0 ? s : first;
            last = s;
        }
    }
    if (first < 0) {
        return false;
    }
    *lo = first;
    *hi = last;
    return true;
}
