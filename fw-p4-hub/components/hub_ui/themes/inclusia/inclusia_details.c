/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "inclusia": the details sheet over every page: a version's channels, names, source, phones and reports with "Listen on
 * the speaker" (plan section 3.2), or a board's long counters. One sheet, built once, filled when it opens and once a second
 * while it is open. Flat and opaque (R6).
 */
#include <stdio.h>
#include <string.h>

#include "inclusia.h"
#include "ui_actions.h"
#include "ui_fonts.h"
#include "ui_lang.h"
#include "ui_model.h"
#include "ui_ov.h"
#include "ui_plan.h"

#define SHEET_W  860
#define SHEET_X  ((INC_W - SHEET_W) / 2)
#define SHEET_Y  (INC_TOP_H + 12)
#define HEAD_W   170
#define VALUE_X  (24 + HEAD_W + 8)
#define VALUE_W  (SHEET_W - VALUE_X - 24)
#define ROWS     8
#define SEP      " \xC2\xB7 "

static struct {
    lv_obj_t *sheet, *title, *close, *listen;
    lv_obj_t *head[ROWS], *value[ROWS];
    int column, board; /* -1 = not what it shows */
} d;

static int s_row;

static void row(const char *head, const char *value)
{
    if (s_row < ROWS) {
        inc_set_text(d.head[s_row], head);
        inc_set_text(d.value[s_row], value);
        s_row++;
    }
}

/* Row by row under each other, as tall as their texts. */
static void layout(void)
{
    int32_t y = 54;
    for (int i = 0; i < ROWS; i++) {
        const bool shown = i < s_row;
        inc_hidden(d.head[i], !shown);
        inc_hidden(d.value[i], !shown);
        if (!shown) {
            continue;
        }
        lv_point_t p;
        lv_text_get_size(&p, lv_label_get_text(d.value[i]), &ui_font_inc_l, 0, 0, VALUE_W, LV_TEXT_FLAG_NONE);
        lv_obj_set_y(d.head[i], y + 3);
        lv_obj_set_y(d.value[i], y);
        lv_obj_set_height(d.value[i], p.y);
        y += p.y + 10;
    }
    const bool listen = d.column >= 0;
    inc_hidden(d.listen, !listen);
    if (listen) {
        lv_obj_set_y(d.listen, y + 4);
        lv_obj_set_state(d.listen, LV_STATE_DISABLED, ui_get_int(UI_SHOW_MODE, 0) != 0);
        y += 64;
    }
    lv_obj_set_height(d.sheet, y + 12);
}

/* What the streams of a version send from, and what their phones report. */
static void fill_column(int c)
{
    const ui_ov_t *ov = ui_ov_get();
    const ui_version_t *v = &ov->vers.v[c];
    const ui_ov_col_t *col = &ov->col[c];
    char s[192];

    inc_set_text(d.title, v->used ? v->name : TR(OV_NOT_USED));
    s_row = 0;
    if (v->ch2 >= 0) {
        snprintf(s, sizeof s, TR(OV_USB_TWO), v->ch + 1, v->ch2 + 1);
    } else {
        snprintf(s, sizeof s, TR(OV_USB_ONE), v->ch + 1);
    }
    if (v->used) {
        size_t n = strlen(s);
        snprintf(s + n, sizeof s - n, SEP "%s", v->stereo ? TR(OV_STEREO) : TR(OV_MONO));
    }
    row(TR(OV_DE_USB), s);
    if (!v->used) {
        layout();
        return;
    }
    snprintf(s, sizeof s, "%s" SEP "%s", v->name, v->lang);
    row(TR(OV_DE_NAME), s);
    if (v->board) {
        snprintf(s, sizeof s, "%c%d", v->board, v->slot + 1);
        size_t n = strlen(s);
        if (v->bcast >= 0) {
            snprintf(s + n, sizeof s - n, SEP "%s", ui_get_str(UI_BC_BADGE, v->bcast));
        }
    } else {
        snprintf(s, sizeof s, "%s", TR(OV_DE_NO_SLOT));
    }
    row(TR(OV_DE_AURACAST), s);

    const hub_ui_plan_t *pl = ui_ov_plan();
    const hub_api_lsn_view_t *view = ui_ov_listeners();
    s[0] = '\0';
    int first = -1;
    for (int k = 0; k < HUB_UI_STREAMS; k++) {
        if (v->streams >> k & 1U) {
            first = first < 0 ? k : first;
        }
    }
    if (first >= 0 && first < pl->known) {
        ui_plan_source_text(&pl->src[first], s, sizeof s);
    }
    if (s[0]) {
        row(TR(OV_DE_SOURCE), s);
    }
    if (view && first >= 0) {
        unsigned phones = 0, direct = 0, multicast = 0, silent = 0, loss = 0;
        int late = 0;
        for (int k = 0; k < HUB_UI_STREAMS; k++) {
            if (v->streams >> k & 1U) {
                const hub_api_lsn_stream_t *st = &view->stream[k + 1];
                phones += st->phones;
                direct += st->direct;
                multicast += st->multicast;
                silent += st->silent;
                loss = st->loss_p95_pml > loss ? st->loss_p95_pml : loss;
                late = st->behind_p95_ms > late ? st->behind_p95_ms : late;
            }
        }
        snprintf(s, sizeof s, TR(OV_DE_PHONES), phones, direct, multicast, silent);
        row(TR(OV_DE_PHONES_HEAD), s);
        if (phones) {
            snprintf(s, sizeof s, TR(OV_DE_REPORTS), (double)loss / 10.0, late);
            row(TR(OV_DE_REPORTS_HEAD), s);
        }
    } else if (col->phones_known) {
        snprintf(s, sizeof s, "%u", (unsigned)col->phones);
        row(TR(OV_DE_PHONES_HEAD), s);
    }
    layout();
}

static void fill_board(int b)
{
    char title[32];
    snprintf(title, sizeof title, TR(OV_AU_BOARD), 'A' + b);
    inc_set_text(d.title, title);
    s_row = 0;
    static const struct {
        ui_text_t label;
        ui_field_t field;
    } rows[] = {{UI_T_HIFI_TX_LINK, UI_TX_LINK},   {UI_T_HIFI_TX_FIRMWARE, UI_TX_FIRMWARE},
                {UI_T_HIFI_TX_BLUETOOTH, UI_TX_BT}, {UI_T_HIFI_TX_INPUT, UI_TX_INPUT},
                {UI_T_HIFI_TX_CLOCK, UI_TX_RATES},  {UI_T_HIFI_TX_CPU, UI_TX_CPU},
                {UI_T_HIFI_TX_SLOTS, UI_TX_SLOTS},  {UI_T_HIFI_TX_EVENT, UI_TX_EVENT}};
    for (size_t k = 0; k < sizeof rows / sizeof rows[0]; k++) {
        row(ui_text(rows[k].label), ui_get_str(rows[k].field, b));
    }
    layout();
}

void inc_details_slow(void)
{
    if (d.sheet == NULL || lv_obj_is_hidden(d.sheet)) {
        return;
    }
    if (d.column >= 0) {
        fill_column(d.column);
    } else if (d.board >= 0) {
        fill_board(d.board);
    }
}

void inc_details_column(int column)
{
    d.column = column;
    d.board = -1;
    fill_column(column);
    inc_hidden(d.sheet, false);
}

void inc_details_board(int board)
{
    d.column = -1;
    d.board = board;
    fill_board(board);
    inc_hidden(d.sheet, false);
}

void inc_details_close(void)
{
    if (d.sheet) {
        inc_hidden(d.sheet, true);
    }
}

bool inc_details_open(void)
{
    return d.sheet && !lv_obj_is_hidden(d.sheet);
}

static void close_clicked(lv_event_t *e)
{
    (void)e;
    inc_details_close();
}

/* A broadcast is heard as its listeners hear it; a phone-only version on its USB channel. Refused in show mode by ui_action(). */
static void listen_clicked(lv_event_t *e)
{
    (void)e;
    if (d.column < 0) {
        return;
    }
    const ui_version_t *v = &ui_ov_get()->vers.v[d.column];
    if (v->bcast >= 0 && ui_action_available(UI_ACT_MONITOR_BC)) {
        ui_action(UI_ACT_MONITOR_BC, v->bcast);
    } else {
        ui_action(UI_ACT_MONITOR, v->ch + 1);
    }
}

void inc_details_build(lv_obj_t *scr)
{
    memset(&d, 0, sizeof d);
    d.column = d.board = -1;
    lv_obj_t *s = d.sheet = lv_obj_create(scr);
    lv_obj_remove_style_all(s);
    lv_obj_set_scrollable(s, false);
    lv_obj_set_clickable(s, true); /* a tap on it does not reach what is under it */
    lv_obj_set_pos(s, SHEET_X, SHEET_Y);
    lv_obj_set_size(s, SHEET_W, 300);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(s, lv_color_hex(INC_PANEL), 0);
    lv_obj_set_style_border_width(s, 1, 0);
    lv_obj_set_style_border_color(s, lv_color_hex(INC_FAINT), 0);
    lv_obj_set_style_radius(s, 3, 0);

    d.title = inc_label(s, &ui_font_inc_xl, INC_TEXT, 24, 12, SHEET_W - 170, 28, LV_TEXT_ALIGN_LEFT);
    d.close = inc_button(s, TR(OV_CLOSE), INC_TEXT, 110, 34);
    lv_obj_set_pos(d.close, SHEET_W - 110 - 12, 10);
    lv_obj_add_event_cb(d.close, close_clicked, LV_EVENT_CLICKED, NULL);
    for (int i = 0; i < ROWS; i++) {
        d.head[i] = inc_caps(s, "", 24, 54, HEAD_W);
        d.value[i] = inc_wrap(s, &ui_font_inc_l, INC_TEXT, VALUE_X, 54, VALUE_W, 22);
    }
    d.listen = inc_button(s, TR(OV_DE_LISTEN), INC_ACCENT, 280, 52);
    lv_obj_set_pos(d.listen, 24, 200);
    lv_obj_add_event_cb(d.listen, listen_clicked, LV_EVENT_CLICKED, NULL);
    inc_hidden(s, true);
}
