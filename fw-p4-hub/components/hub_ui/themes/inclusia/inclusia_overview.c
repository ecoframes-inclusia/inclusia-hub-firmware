/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "inclusia": OVERVIEW: the summary line that opens the ALARMS sheet, the four status cells, the columns of levels.
 */
#include <stdio.h>
#include <string.h>

#include "inclusia.h"
#include "ui_actions.h"
#include "ui_fonts.h"
#include "ui_lang.h"
#include "ui_ov.h"

/* Page coordinates (y = screen y - INC_TOP_H). */
#define SUMMARY_Y   8
#define SUMMARY_H   50
#define CELLS_Y     58
#define CELLS_H     76
#define CELLS_W     (INC_W - 2 * INC_MARGIN)
#define CELL_W      (CELLS_W / UI_OV_CELLS)
#define CELL_MID    50  /* a cell's text is centred here, from the top of the cell */
#define CELL_TEXT_H 50
#define ALARMS_W    190
#define HEADLINE_W  (CELLS_W - 34 - ALARMS_W)
#define SHEET_X     INC_MARGIN
#define SHEET_Y     56
#define SHEET_W     860
#define SHEET_ROWS  UI_OV_SHOWN

static struct {
    lv_obj_t *mark, *headline, *todo, *alarms;
    lv_obj_t *cell[UI_OV_CELLS];
    lv_obj_t *sheet, *row_what[SHEET_ROWS], *row_todo[SHEET_ROWS], *recovered;
    bool sheet_open;
    uint32_t sheet_gen;
} o;

/* ---- the summary line: no word is cut (R13) ---- */

typedef struct {
    const lv_font_t *head, *todo;
    bool head_two_lines;
    char todo_text[UI_TROUBLE_TEXT + 40]; /* "" = it stays on the alarms sheet */
} summary_fit_t;

static bool one_line_fits(const char *text, const lv_font_t *font, int32_t w)
{
    lv_point_t p;
    lv_text_get_size(&p, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return p.x <= w;
}

/* The headline on one line at the largest size that holds it, or at the smallest on the two lines of the summary. Under a
 * one-line headline "what to do", as many of its whole sentences as go on a line: the alarms sheet has them all. */
static bool summary_fit(const char *headline, const char *todo, summary_fit_t *f)
{
    f->head = one_line_fits(headline, &ui_font_inc_xl, HEADLINE_W) ? &ui_font_inc_xl
              : one_line_fits(headline, &ui_font_inc_l, HEADLINE_W) ? &ui_font_inc_l
                                                                    : &ui_font_inc_m;
    f->head_two_lines = !one_line_fits(headline, f->head, HEADLINE_W);
    f->todo = &ui_font_inc_m;
    f->todo_text[0] = '\0';
    if (f->head_two_lines) {
        lv_point_t p;
        lv_text_get_size(&p, headline, f->head, 0, 0, HEADLINE_W, LV_TEXT_FLAG_NONE);
        return p.y <= SUMMARY_H - 4;
    }
    snprintf(f->todo_text, sizeof f->todo_text, "%s", todo);
    while (f->todo_text[0]) {
        if (one_line_fits(f->todo_text, &ui_font_inc_m, HEADLINE_W)) {
            break;
        }
        if (one_line_fits(f->todo_text, &ui_font_inc_s, HEADLINE_W)) {
            f->todo = &ui_font_inc_s;
            break;
        }
        char *last = NULL;
        for (char *p = strstr(f->todo_text, ". "); p; p = strstr(p + 1, ". ")) {
            last = p;
        }
        if (last) {
            last[1] = '\0';
        } else {
            f->todo_text[0] = '\0';
        }
    }
    return true;
}

bool inclusia_summary_fits(const char *headline, const char *todo)
{
    static summary_fit_t f;
    return summary_fit(headline, todo, &f);
}

/* ---- the cells ---- */

/* A cell's text, whole, centred in its height: the largest size that holds it in the lines it has (R13). At the smallest
 * size three lines go in, closer together. Returns false when even that does not hold it. */
static bool cell_set(lv_obj_t *label, const char *text, int32_t w, bool only_if_fits)
{
    static const lv_font_t *const fonts[3] = {&ui_font_inc_l, &ui_font_inc_m, &ui_font_inc_s};
    for (int i = 0; i < 3; i++) {
        const int32_t line_space = i == 2 ? -2 : 0;
        lv_point_t p;
        lv_text_get_size(&p, text, fonts[i], 0, line_space, w, LV_TEXT_FLAG_NONE);
        if (p.y <= CELL_TEXT_H || (i == 2 && !only_if_fits)) {
            inc_font(label, fonts[i]);
            if (lv_obj_get_style_text_line_space(label, LV_PART_MAIN) != line_space) {
                lv_obj_set_style_text_line_space(label, line_space, 0);
            }
            lv_obj_set_y(label, CELLS_Y + CELL_MID - p.y / 2);
            lv_obj_set_height(label, p.y);
            inc_set_text(label, text);
            return true;
        }
    }
    return false;
}

static void sheet_fill(void)
{
    const ui_ov_t *ov = ui_ov_get();
    int32_t y = 44;
    for (int i = 0; i < SHEET_ROWS; i++) {
        const bool shown = i < ov->shown_n;
        inc_hidden(o.row_what[i], !shown);
        inc_hidden(o.row_todo[i], !shown);
        if (!shown) {
            continue;
        }
        char s[UI_TROUBLE_TEXT];
        lv_point_t p;
        ui_trouble_what(&ov->shown[i], s, sizeof s);
        inc_set_text(o.row_what[i], s);
        inc_text_color(o.row_what[i], ui_trouble_danger(&ov->shown[i]) ? INC_ERR : INC_TEXT);
        lv_text_get_size(&p, s, &ui_font_inc_l, 0, 0, SHEET_W - 48, LV_TEXT_FLAG_NONE);
        lv_obj_set_y(o.row_what[i], y);
        lv_obj_set_height(o.row_what[i], p.y);
        y += p.y + 2;
        ui_trouble_todo(&ov->shown[i], s, sizeof s);
        inc_set_text(o.row_todo[i], s);
        lv_text_get_size(&p, s, &ui_font_inc_m, 0, 0, SHEET_W - 48, LV_TEXT_FLAG_NONE);
        lv_obj_set_y(o.row_todo[i], y);
        lv_obj_set_height(o.row_todo[i], p.y);
        y += p.y + 12;
    }
    /* The newest thing that recovered, while there is a note. */
    char note[UI_TROUBLE_TEXT + 40] = "";
    const int64_t now = lv_tick_get();
    for (int r = 0; r < ov->calm.recovered_n && !note[0]; r++) {
        const ui_recovered_t *n = &ov->calm.recovered[r];
        if (n->at_ms) {
            snprintf(note, sizeof note, TR(OV_RECOVERED), (int)((now - n->at_ms) / 60000), n->what);
        }
    }
    inc_set_text(o.recovered, note);
    lv_obj_set_y(o.recovered, y);
    lv_obj_set_height(o.sheet, y + (note[0] ? 34 : 12));
}

void inclusia_alarms_open(bool open)
{
    o.sheet_open = open;
    if (open) {
        sheet_fill();
        o.sheet_gen = ui_ov_get()->shown_gen;
    }
    inc_hidden(o.sheet, !open);
}

static void summary_clicked(lv_event_t *e)
{
    (void)e;
    inclusia_alarms_open(!o.sheet_open);
}

static void close_clicked(lv_event_t *e)
{
    (void)e;
    inclusia_alarms_open(false);
}

void inc_overview_slow(void)
{
    const ui_ov_t *ov = ui_ov_get();
    if (o.headline == NULL) {
        return;
    }
    const uint32_t color = inc_level_color(ov->level);
    inc_set_text(o.mark, ov->level == UI_LEVEL_OK      ? UI_ICON_CHECK_CIRCLE
                         : ov->level == UI_LEVEL_ERROR ? UI_ICON_ERROR
                                                       : UI_ICON_WARNING);
    inc_text_color(o.mark, color);

    static summary_fit_t sf;
    summary_fit(ov->headline, ov->todo, &sf);
    inc_font(o.headline, sf.head);
    inc_set_text(o.headline, ov->headline);
    inc_font(o.todo, sf.todo);
    inc_set_text(o.todo, sf.todo_text);
    inc_hidden(o.todo, sf.todo_text[0] == '\0');
    /* One line, centred on the mark; with "what to do", or wrapped, two lines. */
    lv_obj_set_y(o.headline, SUMMARY_Y + (sf.head_two_lines ? 6 : sf.todo_text[0] ? 2 : 11));
    lv_obj_set_height(o.headline, sf.head_two_lines ? SUMMARY_H - 8 : 28);
    char alarms[48];
    snprintf(alarms, sizeof alarms, "%s " "\xE2\x80\xBA", ov->alarms); /* the chevron: it opens */
    inc_set_text(o.alarms, alarms);
    inc_text_color(o.alarms, ov->shown_n ? INC_WARN : INC_DIM);

    for (int i = 0; i < UI_OV_CELLS; i++) {
        const int32_t w = CELL_W - (i ? 30 : 14);
        /* The film's long title gives up the state, then the time. */
        if (i != UI_OV_CELLS - 1 || !(cell_set(o.cell[i], ov->cell[i], w, true) || cell_set(o.cell[i], ov->film_short[0], w, true))) {
            cell_set(o.cell[i], i == UI_OV_CELLS - 1 ? ov->film_short[1] : ov->cell[i], w, false);
        }
        inc_text_color(o.cell[i], ov->cell_level[i] == UI_LEVEL_WARN    ? INC_WARN
                                                            : ov->cell_level[i] == UI_LEVEL_ERROR ? INC_ERR
                                                                                                  : INC_TEXT);
    }
    if (o.sheet_open && o.sheet_gen != ov->shown_gen) {
        sheet_fill();
        o.sheet_gen = ov->shown_gen;
    }
}

static void build_sheet(lv_obj_t *page)
{
    lv_obj_t *s = o.sheet = lv_obj_create(page);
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

    lv_obj_t *h = inc_label(s, &ui_font_inc_s, INC_DIM, 24, 14, 400, 18, LV_TEXT_ALIGN_LEFT);
    lv_label_set_text(h, TR(OV_ALARMS_HEADING));
    lv_obj_set_style_text_letter_space(h, 2, 0);
    lv_obj_t *c = inc_button(s, TR(OV_CLOSE), INC_TEXT, 110, 32);
    lv_obj_set_pos(c, SHEET_W - 110 - 12, 8);
    lv_obj_add_event_cb(c, close_clicked, LV_EVENT_CLICKED, NULL);
    for (int i = 0; i < SHEET_ROWS; i++) {
        o.row_what[i] = inc_label(s, &ui_font_inc_l, INC_TEXT, 24, 44, SHEET_W - 48, 24, LV_TEXT_ALIGN_LEFT);
        o.row_todo[i] = inc_label(s, &ui_font_inc_m, INC_WARN, 24, 68, SHEET_W - 48, 20, LV_TEXT_ALIGN_LEFT);
        lv_label_set_long_mode(o.row_what[i], LV_LABEL_LONG_MODE_WRAP);
        lv_label_set_long_mode(o.row_todo[i], LV_LABEL_LONG_MODE_WRAP);
    }
    o.recovered = inc_label(s, &ui_font_inc_m, INC_DIM, 24, 100, SHEET_W - 48, 20, LV_TEXT_ALIGN_LEFT);
    inc_hidden(s, true);
}

void inc_overview_build(lv_obj_t *page, const ui_tokens_t *tk)
{
    (void)tk;
    memset(&o, 0, sizeof o);

    /* The summary: a tap anywhere on it opens the alarms. */
    lv_obj_t *sum = lv_obj_create(page);
    lv_obj_remove_style_all(sum);
    lv_obj_set_scrollable(sum, false);
    lv_obj_set_clickable(sum, true);
    lv_obj_set_pos(sum, 0, 0);
    lv_obj_set_size(sum, INC_W, CELLS_Y);
    lv_obj_add_event_cb(sum, summary_clicked, LV_EVENT_CLICKED, NULL);

    o.mark = inc_label(sum, &ui_font_inc_xl, INC_OK, INC_MARGIN, SUMMARY_Y + 14, 28, 30, LV_TEXT_ALIGN_LEFT);
    o.headline = inc_label(sum, &ui_font_inc_xl, INC_TEXT, INC_MARGIN + 34, SUMMARY_Y + 11, CELLS_W - 34 - ALARMS_W, 28,
                           LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(o.headline, LV_LABEL_LONG_MODE_WRAP);
    o.todo = inc_label(sum, &ui_font_inc_m, INC_WARN, INC_MARGIN + 34, SUMMARY_Y + 29, CELLS_W - 34 - ALARMS_W, 20,
                       LV_TEXT_ALIGN_LEFT);
    o.alarms = inc_label(sum, &ui_font_inc_m, INC_DIM, INC_W - INC_MARGIN - ALARMS_W, SUMMARY_Y + 15, ALARMS_W, 20,
                         LV_TEXT_ALIGN_RIGHT);

    /* The four cells. */
    inc_rule(page, INC_LINE, INC_MARGIN, CELLS_Y, CELLS_W, 1);
    inc_rule(page, INC_LINE, INC_MARGIN, CELLS_Y + CELLS_H, CELLS_W, 1);
    const char *const heads[UI_OV_CELLS] = {TR(OV_CELL_AURACAST), TR(OV_CELL_PHONES), TR(OV_CELL_SOUND), TR(OV_CELL_FILM)};
    for (int i = 0; i < UI_OV_CELLS; i++) {
        const int32_t x = INC_MARGIN + i * CELL_W;
        if (i) {
            inc_rule(page, INC_LINE, x, CELLS_Y, 1, CELLS_H);
        }
        const int32_t pad = i ? 16 : 0;
        lv_obj_t *h = inc_label(page, &ui_font_inc_xs, INC_DIM, x + pad, CELLS_Y + 8, CELL_W - pad - 8, 16, LV_TEXT_ALIGN_LEFT);
        lv_label_set_text(h, heads[i]);
        lv_obj_set_style_text_letter_space(h, 1, 0);
        o.cell[i] = inc_label(page, &ui_font_inc_l, INC_TEXT, x + pad, CELLS_Y + 27, CELL_W - pad - 14, 46, LV_TEXT_ALIGN_LEFT);
        lv_label_set_long_mode(o.cell[i], LV_LABEL_LONG_MODE_WRAP); /* two lines (R13) */
    }

    inc_levels_create(page);
    build_sheet(page);
}
