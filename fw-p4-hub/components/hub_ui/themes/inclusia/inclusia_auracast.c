/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "inclusia": AURACAST (plan section 3.2): what is on the air, board by board and slot by slot. A tap on a board opens
 * its long counters; a tap on a slot with a routing-check finding opens the channel router's suggestion. The slots' meters
 * are one drawn object that invalidates only what moved (R7); the texts change once a second at the most.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hub_link.h"
#include "inclusia.h"
#include "ui_fonts.h"
#include "ui_lang.h"
#include "ui_meter.h"
#include "ui_model.h"
#include "ui_ov.h"
#include "ui_screens.h"
#include "ui_route.h"

#define BOARDS     UI_NL
#define SLOTS      SHOW_SLOT_MAX
#define ROWS       (BOARDS * SLOTS)

/* Page coordinates. */
#define TOP_Y      16
#define COL_W      604
#define HEAD_Y     60
#define LINE_Y     96
#define LINE_H     38
#define RULE_Y     138
#define BIG1_Y     146
#define ROW1_Y     166
#define ROW_H      50
#define BIG2_Y     278
#define ROW3_Y     298
#define NOTE_Y     556
#define LINE_EVERY_MS 5000 /* a board's line: its drift and load move every second, and its box is 612 x 46 px */

/* In a row, from its column's left. */
#define NAME_X     46
#define NAME_W     176
#define CHIP_X     226
#define CHIP_W     52
#define METER_X    286
#define SEG_PITCH  5
#define SEG_W      4
#define METER_W    (UI_METER_SEGS * SEG_PITCH)
#define METER_H    10
#define USB_X      (METER_X + METER_W + 8)
#define USB_W      64
#define STATE_X    (USB_X + USB_W + 2)
#define STATE_W    (COL_W - STATE_X)

typedef enum { PART_MONO = 0, PART_LEFT, PART_RIGHT, PART_COPY } part_t;

typedef struct {
    int8_t bc;   /* the broadcast it sends, -1 = none */
    uint8_t part; /* part_t */
    ui_meter_state_t drawn;
    lv_obj_t *row, *code, *name, *sub, *chip, *usb, *state;
} row_t;

static struct {
    lv_obj_t *top, *top_dot, *meters;
    lv_obj_t *title[BOARDS], *pill[BOARDS], *line[BOARDS], *big[BOARDS][2];
    uint32_t line_at[BOARDS];
    int line_state[BOARDS]; /* what the line says apart from its figures; 0: not written yet */
    row_t rows[ROWS];
} a;

static const int32_t k_col_x[BOARDS] = {INC_MARGIN, 652};

static int32_t row_y(int s)
{
    return s < 2 ? ROW1_Y + s * ROW_H : ROW3_Y + (s - 2) * ROW_H;
}

/* ---- the meters: one object ---- */

/* On the screen: a draw callback and lv_obj_invalidate_area() both take screen coordinates. */
static void meter_rect(int r, int32_t *x, int32_t *y)
{
    /* The object starts at the page's top. */
    *x = k_col_x[r / SLOTS] + METER_X;
    *y = INC_TOP_H + row_y(r % SLOTS) + (ROW_H - METER_H) / 2;
}

static uint32_t seg_color(ui_seg_look_t look)
{
    static const uint32_t colors[UI_SEG_LOOKS] = {
        [UI_SEG_TRACK] = INC_TRACK,      [UI_SEG_LOW] = INC_METER_LOW,     [UI_SEG_MID] = INC_METER_MID,
        [UI_SEG_HIGH] = INC_METER_HI,    [UI_SEG_LOW_PEAK] = 0x286041,     [UI_SEG_MID_PEAK] = 0x655A24,
        [UI_SEG_HIGH_PEAK] = 0x6A3120,   [UI_SEG_HOLD] = INC_HOLD,
    };
    return colors[look];
}

static void meters_draw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    for (int r = 0; r < ROWS; r++) {
        if (a.rows[r].bc < 0) {
            continue;
        }
        int32_t x, y;
        meter_rect(r, &x, &y);
        for (int s = 0; s < UI_METER_SEGS; s++) {
            const int32_t x1 = x + s * SEG_PITCH;
            inc_fill(layer, seg_color(ui_meter_seg_look(&a.rows[r].drawn, s)), x1, y, x1 + SEG_W - 1, y + METER_H - 1);
        }
    }
}

static void meter_of(int bc, ui_meter_state_t *m)
{
    const float rms = (float)ui_get_int(UI_BC_METER_RMS, bc) / 10.0f + UI_METER_FLOOR_DB;
    const float peak = (float)ui_get_int(UI_BC_METER_PEAK, bc) / 10.0f + UI_METER_FLOOR_DB;
    m->rms = ui_meter_segs(rms);
    m->peak = ui_meter_segs(peak);
    m->hold = m->peak;
}

void inc_auracast_tick(void)
{
    if (a.meters == NULL) {
        return;
    }
    for (int r = 0; r < ROWS; r++) {
        row_t *w = &a.rows[r];
        if (w->bc < 0) {
            continue;
        }
        ui_meter_state_t now;
        int lo, hi;
        meter_of(w->bc, &now);
        if (ui_meter_diff(&w->drawn, &now, &lo, &hi)) {
            int32_t x, y;
            w->drawn = now;
            meter_rect(r, &x, &y);
            lv_area_t area = {x + lo * SEG_PITCH, y, x + hi * SEG_PITCH + SEG_W - 1, y + METER_H - 1};
            lv_obj_invalidate_area(a.meters, &area);
        }
    }
}

/* ---- the texts ---- */

static int board_of(const show_broadcast_t *b)
{
    return b->board >= 'A' && b->board < 'A' + BOARDS ? b->board - 'A' : -1;
}

/* Who sends what: a stereo broadcast under layout S takes its left, right and mono copy slots. */
static bool place_rows(const show_profile_t *p)
{
    int8_t bc[ROWS];
    uint8_t part[ROWS];
    memset(bc, -1, sizeof bc);
    memset(part, 0, sizeof part);
    for (int i = 0; i < SHOW_MAX_BROADCASTS; i++) {
        const show_broadcast_t *b = &p->bcast[i];
        const int board = board_of(b);
        if (!b->enabled || board < 0) {
            continue;
        }
        if (show_profile_bcast_air_stereo(p, i)) {
            bc[board * SLOTS + SHOW_LAYOUT_S_SLOT_LEFT] = (int8_t)i;
            part[board * SLOTS + SHOW_LAYOUT_S_SLOT_LEFT] = PART_LEFT;
            bc[board * SLOTS + SHOW_LAYOUT_S_SLOT_RIGHT] = (int8_t)i;
            part[board * SLOTS + SHOW_LAYOUT_S_SLOT_RIGHT] = PART_RIGHT;
            bc[board * SLOTS + SHOW_LAYOUT_S_SLOT_MONO_COPY] = (int8_t)i;
            part[board * SLOTS + SHOW_LAYOUT_S_SLOT_MONO_COPY] = PART_COPY;
        } else if (b->slot < SLOTS) {
            bc[board * SLOTS + b->slot] = (int8_t)i;
        }
    }
    bool changed = false;
    for (int r = 0; r < ROWS; r++) {
        changed = changed || a.rows[r].bc != bc[r] || a.rows[r].part != part[r];
        a.rows[r].bc = bc[r];
        a.rows[r].part = part[r];
    }
    return changed;
}

static void fill_row(int r, const show_profile_t *p)
{
    row_t *w = &a.rows[r];
    inc_hidden(w->row, w->bc < 0);
    if (w->bc < 0) {
        return;
    }
    const show_broadcast_t *b = &p->bcast[w->bc];
    char code[8], name[SHOW_BCAST_NAME_MAX] = "", sub[SHOW_PROGRAM_INFO_MAX + 24], usb[24];
    snprintf(code, sizeof code, "%c%d", 'A' + r / SLOTS, r % SLOTS + 1);
    inc_set_text(w->code, code);

    const char *program = ui_get_str(UI_BC_PROGRAM, w->bc);
    switch (w->part) {
        case PART_LEFT:
            snprintf(name, sizeof name, "%s", b->name);
            snprintf(sub, sizeof sub, TR(OV_AU_LEFT), program);
            ui_route_text(ui_get_int(UI_BC_ROUTE_CH, w->bc), -1, false, usb, sizeof usb);
            break;
        case PART_RIGHT:
            snprintf(sub, sizeof sub, TR(OV_AU_RIGHT), program);
            ui_route_text(ui_get_int(UI_BC_ROUTE_CH2, w->bc), -1, false, usb, sizeof usb);
            break;
        case PART_COPY:
            show_mono_copy_name(b->name, name);
            snprintf(sub, sizeof sub, TR(OV_AU_COPY), program);
            snprintf(usb, sizeof usb, "%s", ui_get_str(UI_BC_ROUTE, w->bc));
            break;
        default:
            snprintf(name, sizeof name, "%s", b->name);
            snprintf(sub, sizeof sub, "%s", program);
            snprintf(usb, sizeof usb, "%s", ui_get_str(UI_BC_ROUTE, w->bc));
            break;
    }
    inc_name_and_sub(w->name, w->sub, name, sub, NAME_W);
    inc_set_text(w->usb, usb);

    const bool stereo = w->part == PART_LEFT || w->part == PART_RIGHT;
    inc_set_text(w->chip, w->part == PART_LEFT ? TR(COMMON_SIDE_L) : w->part == PART_RIGHT ? TR(COMMON_SIDE_R) : TR(OV_MONO));
    const uint32_t chip = stereo ? INC_ACCENT : INC_DIM;
    inc_text_color(w->chip, chip);
    inc_border_color(w->chip, chip);

    const char *state = ui_get_str(UI_BC_BADGE, w->bc);
    uint32_t color = inc_level_color((int)ui_get_int(UI_BC_BADGE_LEVEL, w->bc));
    if (ui_get_int(UI_BC_CLIP, w->bc)) {
        state = TR(OV_CLIP);
        color = INC_ERR;
    } else if (ui_get_int(UI_BC_FINDING, w->bc)) {
        state = TR(OV_ROUTE);
        color = INC_WARN;
    }
    inc_set_text(w->state, state);
    inc_text_color(w->state, color);
    lv_point_t size;
    lv_text_get_size(&size, state, &ui_font_inc_xs, 1, 0, STATE_W, LV_TEXT_FLAG_NONE);
    lv_obj_set_height(w->state, size.y);
    lv_obj_set_y(w->state, (ROW_H - size.y) / 2);
}

static void fill_big(int board, int big, const show_profile_t *p)
{
    const int r0 = board * SLOTS + big * 2;
    const int bc = a.rows[r0].bc >= 0 ? a.rows[r0].bc : a.rows[r0 + 1].bc;
    inc_hidden(a.big[board][big], bc < 0);
    if (bc < 0) {
        return;
    }
    const bool stereo = a.rows[r0].part == PART_LEFT;
    char s[64];
    /* The preset's first number is its rate: "48_2_1". */
    snprintf(s, sizeof s, TR(OV_AU_BIG), big + 1, atoi(p->bcast[bc].preset), stereo ? TR(OV_STEREO) : TR(OV_MONO));
    inc_set_text(a.big[board][big], s);
}

static void fill_board(int board)
{
    const hub_s31_info_t si = *ui_ov_board(board);
    bool used = false;
    for (int s = 0; s < SLOTS; s++) {
        used = used || a.rows[board * SLOTS + s].bc >= 0;
    }
    const bool fitted = used || si.link_up;
    inc_pill_set(a.pill[board], fitted ? ui_get_str(UI_TX_BADGE, board) : TR(OV_AU_NOT_FITTED),
                 fitted ? inc_level_color((int)ui_get_int(UI_TX_LEVEL, board)) : INC_DIM);

    /* At once when the state changes, its figures every LINE_EVERY_MS (on the kit this was the page's largest redraw). */
    const int state = 1 + (fitted ? 1 : 0) + (si.link_up ? 2 : 0) + (si.have_info && si.have_status && si.status_age_ms < 3000 ? 4 : 0) +
                      8 * si.status.input_state;
    if (state == a.line_state[board] && lv_tick_elaps(a.line_at[board]) < LINE_EVERY_MS && !ui_screens_refresh_held()) {
        return;
    }
    a.line_state[board] = state;
    a.line_at[board] = lv_tick_get();

    char line[160];
    if (!fitted) {
        snprintf(line, sizeof line, "%s", TR(OV_AU_ABSENT));
    } else if (si.have_info && si.have_status && si.status_age_ms < 3000) {
        const link_status_t *st = &si.status;
        const char *in = st->input_state == 2 ? TR(TX_IN_LOCKED) : st->input_state == 1 ? TR(TX_IN_LOCKING) : TR(TX_IN_NO_CLOCK);
        snprintf(line, sizeof line, TR(OV_AU_LINE), si.link_up ? TR(TX_UP) : TR(TX_DOWN), si.info.fw_version,
                 st->cpu_enc_pct + st->cpu_other_pct, in, (double)st->drift_mppm / 1000.0);
    } else {
        snprintf(line, sizeof line, "%s", si.link_up ? TR(TX_NO_STATUS) : ui_get_str(UI_TX_BADGE, board));
    }
    inc_set_text(a.line[board], line);
}

void inc_auracast_slow(void)
{
    if (a.top == NULL) {
        return;
    }
    const show_profile_t *p = ui_ov_profile();
    const ui_ov_t *ov = ui_ov_get();
    const hub_api_presentation_t pr = *ui_ov_presentation();
    if (place_rows(p)) {
        lv_obj_invalidate(a.meters);
    }

    char s[224];
    size_t used = (size_t)snprintf(s, sizeof s, "%s", ov->air_line);
    if (pr.presentation_ms && used < sizeof s) {
        used += (size_t)snprintf(s + used, sizeof s - used, TR(OV_AU_T), (unsigned)pr.presentation_ms);
    }
    if (pr.paths && pr.auracast.latency_us && used < sizeof s) {
        used += (size_t)snprintf(s + used, sizeof s - used, TR(OV_AU_PATH), (unsigned)(pr.auracast.latency_us / 1000));
    }
    if (used < sizeof s) {
        snprintf(s + used, sizeof s - used, "%s", p->auracast_layout == SHOW_AURACAST_LAYOUT_S ? TR(OV_AU_LAYOUT_S) : TR(OV_AU_LAYOUT_A));
    }
    inc_set_text(a.top, s);
    inc_bg_color(a.top_dot, inc_level_color((int)ui_get_int(UI_AIR_LEVEL, 0)));

    for (int b = 0; b < BOARDS; b++) {
        fill_board(b);
        fill_big(b, 0, p);
        fill_big(b, 1, p);
    }
    for (int r = 0; r < ROWS; r++) {
        fill_row(r, p);
    }
    inc_auracast_tick();
}

static void board_clicked(lv_event_t *e)
{
    inc_details_board((int)(intptr_t)lv_event_get_user_data(e));
}

/* A slot with a finding: the channel router's suggestion. */
static void row_clicked(lv_event_t *e)
{
    const row_t *w = &a.rows[(int)(intptr_t)lv_event_get_user_data(e)];
    if (w->bc >= 0 && ui_get_int(UI_BC_FINDING, w->bc)) {
        ui_route_show(w->bc);
    }
}

static void build_row(lv_obj_t *page, int r)
{
    row_t *w = &a.rows[r];
    const int32_t x = k_col_x[r / SLOTS], y = row_y(r % SLOTS);
    w->bc = -1;
    /* The row holds its labels; the meter is drawn on the object under it. */
    lv_obj_t *o = w->row = inc_hit(page, x, y, COL_W, ROW_H, row_clicked, (void *)(intptr_t)r);
    inc_rule(o, INC_LINE, 0, ROW_H - 1, COL_W, 1);
    w->code = inc_label(o, &ui_font_inc_l, INC_ACCENT, 0, 14, NAME_X - 4, 22, LV_TEXT_ALIGN_LEFT);
    w->name = inc_wrap(o, &ui_font_inc_l, INC_TEXT, NAME_X, 4, NAME_W, 22);
    w->sub = inc_label(o, &ui_font_inc_s, INC_DIM, NAME_X, 26, NAME_W, 20, LV_TEXT_ALIGN_LEFT);
    w->chip = inc_chip(o, CHIP_X, (ROW_H - 24) / 2, CHIP_W, 24);
    w->usb = inc_label(o, &ui_font_inc_s, INC_DIM, USB_X, 16, USB_W, 20, LV_TEXT_ALIGN_LEFT);
    w->state = inc_wrap(o, &ui_font_inc_xs, INC_DIM, STATE_X, 8, STATE_W, 34);
    lv_obj_set_style_text_align(w->state, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_letter_space(w->state, 1, 0);
}

void inc_auracast_build(lv_obj_t *page, const ui_tokens_t *tk)
{
    (void)tk;
    memset(&a, 0, sizeof a);

    a.meters = lv_obj_create(page);
    lv_obj_remove_style_all(a.meters);
    lv_obj_set_clickable(a.meters, false);
    lv_obj_set_scrollable(a.meters, false);
    lv_obj_set_pos(a.meters, 0, 0);
    lv_obj_set_size(a.meters, INC_W, INC_PAGE_H);
    lv_obj_add_event_cb(a.meters, meters_draw, LV_EVENT_DRAW_MAIN, NULL);

    a.top_dot = inc_rule(page, INC_FAINT, INC_MARGIN, TOP_Y + 7, 8, 8);
    lv_obj_set_style_radius(a.top_dot, LV_RADIUS_CIRCLE, 0);
    a.top = inc_label(page, &ui_font_inc_l, INC_TEXT, INC_MARGIN + 16, TOP_Y, INC_W - 2 * INC_MARGIN - 16, 22, LV_TEXT_ALIGN_LEFT);

    for (int b = 0; b < BOARDS; b++) {
        const int32_t x = k_col_x[b];
        char title[32];
        snprintf(title, sizeof title, TR(OV_AU_BOARD), 'A' + b);
        lv_point_t p;
        lv_text_get_size(&p, title, &ui_font_inc_xl, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        a.title[b] = inc_label(page, &ui_font_inc_xl, INC_TEXT, x, HEAD_Y, p.x + 2, 28, LV_TEXT_ALIGN_LEFT);
        lv_label_set_text(a.title[b], title);
        a.pill[b] = inc_pill(page, x + p.x + 14, HEAD_Y + 2);
        a.line[b] = inc_wrap(page, &ui_font_inc_m, INC_DIM, x, LINE_Y, COL_W, LINE_H);
        inc_hit(page, x, HEAD_Y, COL_W, RULE_Y - HEAD_Y, board_clicked, (void *)(intptr_t)b);
        inc_rule(page, INC_LINE, x, RULE_Y, COL_W, 1);
        a.big[b][0] = inc_caps(page, "", x, BIG1_Y, COL_W);
        a.big[b][1] = inc_caps(page, "", x, BIG2_Y, COL_W);
    }
    for (int r = 0; r < ROWS; r++) {
        build_row(page, r);
    }
    lv_obj_t *note = inc_wrap(page, &ui_font_inc_m, INC_DIM, INC_MARGIN, NOTE_Y, INC_W - 2 * INC_MARGIN, 40);
    lv_label_set_text(note, TR(OV_AU_NOTE));
}
