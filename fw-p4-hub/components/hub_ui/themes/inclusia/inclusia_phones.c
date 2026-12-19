/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "inclusia": PHONES (plan section 3.2): who listens, the Wi-Fi's airtime and the encoder card; the plan and what goes
 * with the sound; one row per stream in two columns. The table is one drawn object, 16 rows of labels would be about 130
 * objects, and a change invalidates only its own cell. Nothing live sits on a shape (R6). A tap on a row opens its details.
 */
#include <stdio.h>
#include <string.h>

#include "inclusia.h"
#include "ui_fit.h"
#include "ui_fonts.h"
#include "ui_lang.h"
#include "ui_model.h"
#include "ui_ov.h"
#include "ui_plan.h"

/* Page coordinates. */
#define CELL_Y     6
#define CELL_W     411
#define BIG_Y      24
#define SUB_Y      70
#define CELLS_END  94
#define LINE1_Y    98
#define LINE_H     19
#define TABLE_Y    172 /* the table object: the heads, then the rows */
#define HEAD_H     20
#define ROW_H      50
#define ROWS_PER   8
#define ROWS_MAX   (2 * ROWS_PER)
#define COL_W      600
#define DIRECT_W   940 /* the phones with a copy; the setting beside it takes what is left */

/* The cells of a row, from its column's left: [from, to]. */
#define C_NAME     0
#define C_NAME_E   160
#define C_CHIP     166
#define C_CHIP_E   232
#define C_PHONES_E 298
#define C_LOSS_E   362
#define C_LATE_E   434
#define C_SRC      442
#define C_SRC_E    498
#define C_STATE_E  (COL_W - 1)
#define SEP        " \xC2\xB7 "

typedef struct {
    int8_t column;           /* the OVERVIEW column it belongs to; -1 = no row */
    bool stereo;
    ui_fit_t name;           /* one or two lines, whichever fits (R13) */
    char sub[SHOW_PROGRAM_INFO_MAX];
    char phones[8], loss[12], late[12], src[UI_PLAN_SRC_LEN], state[24];
    uint32_t state_color;
} row_t;

static struct {
    lv_obj_t *table;
    lv_obj_t *big[3], *sub[3], *plan_head, *plan, *line2, *direct, *setting, *setting_note, *plan_note;
    row_t rows[ROWS_MAX];
    int unfit;
} p;

static const lv_font_t *const k_name_font[3] = {&ui_font_inc_l, &ui_font_inc_m, &ui_font_inc_s};

static int32_t col_x(int r)
{
    return r < ROWS_PER ? INC_MARGIN : 656;
}

static int32_t row_top(int r)
{
    return TABLE_Y + HEAD_H + (r % ROWS_PER) * ROW_H;
}

static int32_t name_width(const char *s, size_t bytes, int size, void *ctx)
{
    (void)ctx;
    char buf[UI_FIT_LINE_MAX * 2];
    bytes = bytes < sizeof buf - 1 ? bytes : sizeof buf - 1;
    memcpy(buf, s, bytes);
    buf[bytes] = '\0';
    lv_point_t pt;
    lv_text_get_size(&pt, buf, k_name_font[size], 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return pt.x;
}

static void outline(lv_layer_t *layer, uint32_t color, int32_t x1, int32_t y1, int32_t x2, int32_t y2)
{
    inc_fill(layer, color, x1, y1, x2, y1);
    inc_fill(layer, color, x1, y2, x2, y2);
    inc_fill(layer, color, x1, y1 + 1, x1, y2 - 1);
    inc_fill(layer, color, x2, y1 + 1, x2, y2 - 1);
}

static void draw_heads(lv_layer_t *layer, int32_t x, int32_t y)
{
    const lv_font_t *f = &ui_font_inc_xs;
    inc_text(layer, TR(OV_PH_STREAM), f, INC_DIM, x + C_NAME, y, x + C_NAME_E, y + 16, LV_TEXT_ALIGN_LEFT, 1);
    inc_text(layer, TR(OV_PH_SOUND), f, INC_DIM, x + C_CHIP, y, x + C_CHIP_E, y + 16, LV_TEXT_ALIGN_LEFT, 1);
    inc_text(layer, TR(OV_PH_PHONES), f, INC_DIM, x + C_CHIP_E, y, x + C_PHONES_E, y + 16, LV_TEXT_ALIGN_RIGHT, 1);
    static char loss[24]; /* drawn after this returns: not on the stack */
    snprintf(loss, sizeof loss, TR(OV_PH_LOSS), "%");
    inc_text(layer, loss, f, INC_DIM, x + C_PHONES_E, y, x + C_LOSS_E, y + 16, LV_TEXT_ALIGN_RIGHT, 1);
    inc_text(layer, TR(OV_PH_LATE), f, INC_DIM, x + C_LOSS_E, y, x + C_LATE_E, y + 16, LV_TEXT_ALIGN_RIGHT, 1);
    inc_text(layer, TR(OV_PH_SOURCE), f, INC_DIM, x + C_SRC, y, x + C_SRC_E + 10, y + 16, LV_TEXT_ALIGN_LEFT, 1);
    inc_text(layer, TR(OV_PH_STATE), f, INC_DIM, x + C_SRC_E, y, x + C_STATE_E, y + 16, LV_TEXT_ALIGN_RIGHT, 1);
    inc_fill(layer, INC_LINE, x, y + HEAD_H - 1, x + COL_W - 1, y + HEAD_H - 1);
}

static void draw_row(lv_layer_t *layer, const row_t *w, int32_t x, int32_t y)
{
    const lv_font_t *name = k_name_font[w->name.size];
    if (w->name.line2[0]) {
        inc_text(layer, w->name.line1, name, INC_TEXT, x, y + 4, x + C_NAME_E, y + 24, LV_TEXT_ALIGN_LEFT, 0);
        inc_text(layer, w->name.line2, name, INC_TEXT, x, y + 24, x + C_NAME_E, y + 46, LV_TEXT_ALIGN_LEFT, 0);
    } else {
        inc_text(layer, w->name.line1, name, INC_TEXT, x, y + 5, x + C_NAME_E, y + 27, LV_TEXT_ALIGN_LEFT, 0);
        inc_text(layer, w->sub, &ui_font_inc_s, INC_DIM, x, y + 27, x + C_NAME_E, y + 46, LV_TEXT_ALIGN_LEFT, 0);
    }
    const uint32_t chip = w->stereo ? INC_ACCENT : INC_DIM;
    outline(layer, chip, x + C_CHIP, y + 13, x + C_CHIP_E - 1, y + 36);
    inc_text(layer, w->stereo ? TR(OV_STEREO) : TR(OV_MONO), &ui_font_inc_xs, chip, x + C_CHIP, y + 16, x + C_CHIP_E - 1, y + 34,
             LV_TEXT_ALIGN_CENTER, 1);
    inc_text(layer, w->phones, &ui_font_inc_l, INC_TEXT, x + C_CHIP_E, y + 14, x + C_PHONES_E, y + 36, LV_TEXT_ALIGN_RIGHT, 0);
    inc_text(layer, w->loss, &ui_font_inc_l, INC_TEXT, x + C_PHONES_E, y + 14, x + C_LOSS_E, y + 36, LV_TEXT_ALIGN_RIGHT, 0);
    inc_text(layer, w->late, &ui_font_inc_l, INC_TEXT, x + C_LOSS_E, y + 14, x + C_LATE_E, y + 36, LV_TEXT_ALIGN_RIGHT, 0);
    inc_text(layer, w->src, &ui_font_inc_s, INC_DIM, x + C_SRC, y + 16, x + C_SRC_E, y + 36, LV_TEXT_ALIGN_LEFT, 0);
    inc_text(layer, w->state, &ui_font_inc_xs, w->state_color, x + C_SRC_E, y + 16, x + C_STATE_E, y + 34, LV_TEXT_ALIGN_RIGHT, 1);
    inc_fill(layer, INC_LINE, x, y + ROW_H - 1, x + COL_W - 1, y + ROW_H - 1);
}

static void table_draw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    const int32_t dy = INC_TOP_H;
    draw_heads(layer, col_x(0), TABLE_Y + dy);
    if (p.rows[ROWS_PER].column >= 0) {
        draw_heads(layer, col_x(ROWS_PER), TABLE_Y + dy);
    }
    for (int r = 0; r < ROWS_MAX; r++) {
        if (p.rows[r].column >= 0) {
            draw_row(layer, &p.rows[r], col_x(r), row_top(r) + dy);
        }
    }
}

static void table_clicked(lv_event_t *e)
{
    (void)e;
    lv_point_t pt;
    lv_indev_get_point(lv_indev_active(), &pt);
    const int32_t y = pt.y - INC_TOP_H - TABLE_Y - HEAD_H;
    if (y < 0) {
        return;
    }
    const int r = (int)(y / ROW_H) + (pt.x >= col_x(ROWS_PER) ? ROWS_PER : 0);
    if (r < ROWS_MAX && p.rows[r].column >= 0) {
        inc_details_column(p.rows[r].column);
    }
}

/* ---- the rows ---- */

static void fill_row(row_t *w, int column, int k)
{
    const ui_ov_t *ov = ui_ov_get();
    const ui_version_t *v = &ov->vers.v[column];
    const show_profile_t *prof = ui_ov_profile();
    const hub_ui_plan_t *pl = ui_ov_plan();
    const hub_api_lsn_view_t *view = ui_ov_listeners();

    memset(w, 0, sizeof *w);
    w->column = (int8_t)column;
    w->stereo = v->stereo;
    const char *name = k < SHOW_MAX_BROADCASTS ? prof->bcast[k].name : prof->phone[k - SHOW_MAX_BROADCASTS].name;
    const char *info = k < SHOW_MAX_BROADCASTS ? prof->bcast[k].program_info : prof->phone[k - SHOW_MAX_BROADCASTS].program_info;
    const char *lang = k < SHOW_MAX_BROADCASTS ? prof->bcast[k].lang : prof->phone[k - SHOW_MAX_BROADCASTS].lang;
    ui_fit_text(name, C_NAME_E - C_NAME, 3, name_width, NULL, &w->name);
    p.unfit += !w->name.fits;
    /* The second line: its program info, else the language's name; left out when it does not fit, the details sheet has it. */
    const char *lang_name = ui_lang_language_name(lang);
    const char *sub = info[0] && inc_line_fits(info, &ui_font_inc_s, C_NAME_E - C_NAME) ? info : lang_name ? lang_name : lang;
    if (inc_line_fits(sub, &ui_font_inc_s, C_NAME_E - C_NAME)) {
        snprintf(w->sub, sizeof w->sub, "%s", sub);
    }
    const hub_api_lsn_stream_t *st = view ? &view->stream[k + 1] : NULL;
    if (st) {
        snprintf(w->phones, sizeof w->phones, "%u", (unsigned)st->phones);
    } else {
        snprintf(w->phones, sizeof w->phones, "--");
    }
    if (st && st->phones) {
        snprintf(w->loss, sizeof w->loss, "%.1f", (double)st->loss_p95_pml / 10.0);
        snprintf(w->late, sizeof w->late, "%d", (int)st->behind_p95_ms);
    } else {
        snprintf(w->loss, sizeof w->loss, "--");
        snprintf(w->late, sizeof w->late, "--");
    }
    if (ui_ov_net()->encoder_all >> k & 1U) {
        snprintf(w->src, sizeof w->src, "%s", TR(OV_PH_SRC_CARD));
    } else if (k < pl->known) {
        ui_plan_source_text(&pl->src[k], w->src, sizeof w->src);
    }
    p.unfit += !inc_line_fits(w->src, &ui_font_inc_s, C_SRC_E - C_SRC);
    /* The plan knows the first streams; the hub's own report says it for the others. */
    ui_level_t level;
    const char *state = ui_model_stream_state(k, &level);
    const hub_api_phone_live_t *live = k >= SHOW_MAX_BROADCASTS ? ui_ov_phone_live(k - SHOW_MAX_BROADCASTS) : NULL;
    if (live && k >= pl->known) {
        const bool on = live->air == HUB_API_PHONE_ON_AIR;
        state = on ? TR(PHONE_ON_PHONES) : TR(PHONE_WAITING);
        level = on ? UI_LEVEL_OK : UI_LEVEL_WARN;
    }
    snprintf(w->state, sizeof w->state, "%s", state);
    p.unfit += !inc_line_fits(w->state, &ui_font_inc_xs, C_STATE_E - C_SRC_E - 12);
    w->state_color = inc_level_color(level);
}

static void invalidate_row(int r)
{
    /* The object starts at TABLE_Y of the page. */
    const int32_t x = col_x(r), y = row_top(r) + INC_TOP_H;
    lv_area_t area = {x, y, x + COL_W - 1, y + ROW_H - 1};
    lv_obj_invalidate_area(p.table, &area);
}

static void fill_rows(void)
{
    const ui_ov_t *ov = ui_ov_get();
    static row_t now;
    int r = 0;
    p.unfit = 0;
    const bool second = p.rows[ROWS_PER].column >= 0;
    for (int c = 0; c < ov->vers.count; c++) {
        const ui_version_t *v = &ov->vers.v[c];
        for (int k = 0; v->used && k < HUB_UI_STREAMS && r < ROWS_MAX; k++) {
            if (v->streams >> k & 1U) {
                fill_row(&now, c, k);
                if (memcmp(&now, &p.rows[r], sizeof now) != 0) {
                    p.rows[r] = now;
                    invalidate_row(r);
                }
                r++;
            }
        }
    }
    for (; r < ROWS_MAX; r++) {
        if (p.rows[r].column >= 0) {
            memset(&p.rows[r], 0, sizeof p.rows[r]);
            p.rows[r].column = -1;
            invalidate_row(r);
        }
    }
    if (second != (p.rows[ROWS_PER].column >= 0)) {
        lv_obj_invalidate(p.table); /* the second column's heads */
    }
}

/* ---- the cells and the lines ---- */

static void fill_listening(void)
{
    const hub_api_lsn_summary_t ls = *ui_ov_summary();
    char s[96];
    if (ls.on) {
        snprintf(s, sizeof s, "%u", (unsigned)ls.totals.phones);
        inc_set_text(p.big[0], s);
        snprintf(s, sizeof s, TR(OV_PH_LISTENING_SUB), (unsigned)ls.totals.direct, (unsigned)ls.totals.multicast, (unsigned)ls.totals.silent);
        inc_set_text(p.sub[0], s);
    } else {
        inc_set_text(p.big[0], "--");
        inc_set_text(p.sub[0], TR(OV_PH_REPORTS_OFF));
    }
}

static void fill_air(void)
{
    const hub_api_plan_card_t *card = &ui_ov_plan()->card;
    char s[96];
    if (card->air_permille) {
        snprintf(s, sizeof s, "%d %%", (int)((card->air_permille + 5) / 10));
        inc_set_text(p.big[1], s);
        inc_text_color(p.big[1], card->air_over ? INC_ERR : INC_TEXT);
        inc_set_text(p.sub[1], card->air_over ? TR(OV_PH_AIR_OVER) : TR(OV_PH_AIR_SUB));
    } else {
        inc_set_text(p.big[1], "--");
        inc_set_text(p.sub[1], TR(OV_PH_AIR_NONE));
    }
}

static void fill_card(void)
{
    const net_mcast_stats_t *n = ui_ov_net();
    char s[96];
    if (!n->encoder_registered) {
        inc_set_text(p.big[2], TR(OV_PH_CARD_NONE));
        inc_set_text(p.sub[2], "");
        inc_text_color(p.big[2], INC_DIM);
        return;
    }
    inc_set_text(p.big[2], n->encoder_adopted ? TR(OV_PH_CARD_RUNNING) : TR(OV_PH_CARD_LOST));
    inc_text_color(p.big[2], n->encoder_adopted ? INC_TEXT : INC_WARN);
    int streams = 0;
    for (int k = 0; k < HUB_UI_STREAMS; k++) {
        streams += n->encoder_all >> k & 1U;
    }
    snprintf(s, sizeof s, TR(OV_PH_CARD_SUB), streams, (unsigned)n->encoder_kbps, (unsigned)((n->encoder_load_permille + 5) / 10),
             (unsigned long)n->encoder_losses);
    inc_set_text(p.sub[2], s);
}

/* The captions on phones, the AD text and the reports in a sentence. */
static void captions_line(char *out, size_t size)
{
    const hub_ui_captions_t *cc = ui_ov_captions();
    size_t used = 0;
    out[0] = '\0';
    if (cc->accepts) {
        char subs[96] = "", ad[64] = "";
        for (int i = 0; i < HUB_API_CC_SESSIONS; i++) {
            const hub_ui_caption_session_t *c = &cc->session[i];
            if (c->used) {
                char *to = c->kind == HUB_API_CC_AD ? ad : subs;
                const size_t cap = c->kind == HUB_API_CC_AD ? sizeof ad : sizeof subs;
                const size_t n = strlen(to);
                snprintf(to + n, cap - n, "%s%s", n ? ", " : "", c->label);
            }
        }
        used = (size_t)snprintf(out, size, TR(OV_PH_CAPTIONS), subs[0] ? subs : TR(OV_PH_NONE));
        if (ad[0] && used < size) {
            used += (size_t)snprintf(out + used, size - used, TR(OV_PH_AD_TEXT), ad);
        }
    }
    if (used < size) {
        snprintf(out + used, size - used, "%s%s", used ? " " : "", ui_ov_listeners() ? TR(OV_PH_REPORTS_ON) : TR(OV_PH_REPORTS_NONE));
    }
}

void inc_phones_slow(void)
{
    if (p.table == NULL) {
        return;
    }
    fill_listening();
    fill_air();
    fill_card();
    char line[224];
    captions_line(line, sizeof line);
    inc_set_text(p.line2, line);
    inc_font(p.direct, inc_line_fits(lv_label_get_text(p.direct), &ui_font_inc_m, DIRECT_W) ? &ui_font_inc_m : &ui_font_inc_s);
    fill_rows();
}

int inclusia_phones_unfit(void)
{
    return p.unfit;
}

void inc_phones_build(lv_obj_t *page, const ui_tokens_t *tk)
{
    (void)tk;
    memset(&p, 0, sizeof p);
    for (int r = 0; r < ROWS_MAX; r++) {
        p.rows[r].column = -1;
    }
    static const ui_text_t heads[3] = {UI_T_OV_PH_LISTENING, UI_T_OV_PH_AIRTIME, UI_T_OV_PH_CARD};
    for (int i = 0; i < 3; i++) {
        const int32_t x = INC_MARGIN + i * CELL_W;
        const int32_t pad = i ? 16 : 0;
        if (i) {
            inc_rule(page, INC_LINE, x, CELL_Y, 1, CELLS_END - CELL_Y);
        }
        inc_caps(page, ui_text(heads[i]), x + pad, CELL_Y, CELL_W - pad);
        p.big[i] = inc_label(page, &ui_font_inc_big, INC_TEXT, x + pad, BIG_Y, CELL_W - pad - 8, 44, LV_TEXT_ALIGN_LEFT);
        p.sub[i] = inc_label(page, &ui_font_inc_m, INC_DIM, x + pad, SUB_Y, CELL_W - pad - 8, 20, LV_TEXT_ALIGN_LEFT);
    }
    inc_rule(page, INC_LINE, INC_MARGIN, CELLS_END, INC_W - 2 * INC_MARGIN, 1);

    /* The plan's line in the hub's words, its warning if it has one; captions and reports; the phones with a copy. */
    const int32_t w = INC_W - 2 * INC_MARGIN;
    lv_point_t size;
    lv_text_get_size(&size, TR(OV_PH_PLAN), &ui_font_inc_m, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    const int32_t head_w = size.x + 6;
    lv_obj_t *head = inc_label(page, &ui_font_inc_m, INC_TEXT, INC_MARGIN, LINE1_Y, head_w, LINE_H, LV_TEXT_ALIGN_LEFT);
    lv_label_set_text(head, TR(OV_PH_PLAN));
    p.plan = inc_label(page, &ui_font_inc_m, INC_DIM, INC_MARGIN + head_w, LINE1_Y, w - head_w, LINE_H, LV_TEXT_ALIGN_LEFT);
    ui_bind_text(p.plan, UI_PLAN_TEXT, 0, NULL);
    static uint32_t plan[UI_LEVELS] = {INC_DIM, INC_DIM, INC_WARN, INC_ERR};
    ui_bind_text_color(p.plan, UI_PLAN_LEVEL, 0, plan);
    p.line2 = inc_label(page, &ui_font_inc_m, INC_DIM, INC_MARGIN, LINE1_Y + LINE_H, w, LINE_H, LV_TEXT_ALIGN_LEFT);
    p.plan_note = inc_label(page, &ui_font_inc_m, INC_WARN, INC_MARGIN, LINE1_Y + LINE_H, w, LINE_H, LV_TEXT_ALIGN_LEFT);
    ui_bind_text(p.plan_note, UI_PLAN_NOTE, 0, NULL);
    ui_bind_visible(p.plan_note, UI_PLAN_NOTE_SHOWN, 0);
    p.direct = inc_label(page, &ui_font_inc_m, INC_DIM, INC_MARGIN, LINE1_Y + 2 * LINE_H, DIRECT_W, LINE_H, LV_TEXT_ALIGN_LEFT);
    ui_bind_text(p.direct, UI_DIRECT_TEXT, 0, NULL);
    static uint32_t direct[UI_LEVELS] = {INC_DIM, INC_DIM, INC_WARN, INC_WARN};
    ui_bind_text_color(p.direct, UI_DIRECT_LEVEL, 0, direct);
    ui_bind_visible(p.direct, UI_DIRECT_ON, 0);
    p.setting = inc_label(page, &ui_font_inc_m, INC_DIM, INC_MARGIN + DIRECT_W + 8, LINE1_Y + 2 * LINE_H, w - DIRECT_W - 8, LINE_H, LV_TEXT_ALIGN_RIGHT);
    ui_bind_text(p.setting, UI_DIRECT_SETTING, 0, NULL);
    ui_bind_visible(p.setting, UI_DIRECT_SETTING_SHOWN, 0);
    p.setting_note = inc_label(page, &ui_font_inc_m, INC_WARN, INC_MARGIN, LINE1_Y + 3 * LINE_H, w, LINE_H, LV_TEXT_ALIGN_LEFT);
    ui_bind_text(p.setting_note, UI_DIRECT_SETTING_NOTE, 0, NULL);
    ui_bind_visible(p.setting_note, UI_DIRECT_SETTING_NOTE_SHOWN, 0);

    p.table = lv_obj_create(page);
    lv_obj_remove_style_all(p.table);
    lv_obj_set_scrollable(p.table, false);
    lv_obj_set_clickable(p.table, true);
    lv_obj_set_pos(p.table, 0, TABLE_Y);
    lv_obj_set_size(p.table, INC_W, INC_PAGE_H - TABLE_Y);
    lv_obj_add_event_cb(p.table, table_draw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(p.table, table_clicked, LV_EVENT_CLICKED, NULL);
}
