/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "hifi-blue", page SHOW: the four broadcasts as vertical level meters on a common dB
 * scale. A grid keeps every row in line:
 *
 *    +------------------------------------------------------------------+   now playing (ADR-0017),
 *    | (o PLAYING)  Ο δρόμος του νερού                    LEFT 1:29:55 |   only while a Show Player
 *    |  TC 00:02:05:10  Next: Salt at 21:00 . film 1 of 5               |   reports: the meters give
 *    | ======-------------------------------------------- (progress)    |   up its height
 *    +------------------------------------------------------------------+
 *            INT        EL         AD        KIDS
 *          (o ON AIR) (o ON AIR) (o ON AIR) (o NO LINK)   status pill
 *           o CLIP  o SILENT ...                          indicator lamps
 *     0 -  +----+     +----+     +----+     +----+         meter bridge: RMS bars (blue to cyan;
 *   -10 -  |    |     |    |     |    |     |    |         amber above -6 dBFS peak, red above
 *   ...    |####|     |####|     |    |     |####|         -1), a thin peak-hold line, faint
 *   -60 -  +----+     +----+     +----+     +----+         guide lines every 10 dB
 *    dB    -17.1      -26.3       --        -21.0         RMS
 *        peak -1.7 dBFS ...                               note
 *        Cinema INT  Cinema EL   ...                      name
 *        International ...                                program info
 *
 * The meter bridge (scale, guide lines, the four meters) is one object that draws itself: as
 * separate widgets it took more than half of this page's LVGL heap.
 *
 * PHONE ONLY (ADR-0019) is the same page for the phone-only streams in this film's plan (ADR-0025), four to
 * a page (PHONE ONLY 2 and 3 for the fifth to twelfth): its pill says whether the phones get it (ON PHONES,
 * WAITING, QUIET, OVERLOAD), and the third lamp's place shows its USB route ("USB 5"). While the hub reports
 * a plan, the plan's line ("6 phone streams - 96 kbit/s ...") takes the now-playing strip's place, and the
 * program info's row says the route and its source instead ("USB 5 · laptop: late", amber or red when it
 * warns): the lamps' row has no room for both. A column without a stream is empty (SHOW keeps its four broadcasts' columns as they were).
 * The row has these pages only while the plan has that many phone-only streams (hifi.c).
 */
#include "hifi.h"

#include "ui_route.h"

#define SCALE_W  80 /* grid column of the dB scale */
#define ROW_PILL 44
#define ROW_LAMP 30
#define ROW_RMS  52
#define ROW_NOTE 28
#define ROW_NAME 40
#define ROW_PROG 28
#define ROW_GAP  6
#define BAR_W    40
#define INSET_Y  14 /* room above 0 and below -60 for the scale's labels */
#define SPINE_X  70 /* the scale's line, from the left of the bridge */
#define WARN_DB  6  /* the scale's line is amber from -6 dBFS up */
#define ROW_NP   88 /* the now-playing strip, while a player reports (0 otherwise) */
#define NP_STATE_W 250 /* its columns: state and timecode, the film (the rest), the big time */
#define NP_BIG_W   330
#define NP_BAR_H   3
#define ROW_PLAN   34 /* the plan's line on the PHONE ONLY pages, while the hub reports a plan (0 otherwise) */

/* Meter colours by ui_level_t: {top, bottom} of the gradient. */
static const uint32_t k_meter[UI_LEVELS][2] = {
    {HIFI_CYAN, HIFI_BLUE_DEEP}, /* NEUTRAL: as OK */
    {HIFI_CYAN, HIFI_BLUE_DEEP}, /* OK */
    {0xFFD58A, 0xC98A16},        /* WARN: peaks above -6 dBFS */
    {0xFF8A96, 0xC21F3A},        /* ERROR: peaks above -1 dBFS */
};

/* ---- the meter bridge ---- */

/* What a meter bridge shows: the broadcasts, or a page of the listed phone-only streams (columns 0..3 are
 * entries base..base+3 of fs's fields: the PHONE ONLY page on show, ui_model_phone_page()). */
typedef struct {
    const ui_stream_fields_t *fs;
    int base;
} bridge_t;

static const bridge_t k_bridge[2] = {{&ui_bc_fields, 0}, {&ui_ps_fields, 0}};

static int32_t meter_value(ui_field_t f, int i)
{
    int32_t v = lv_subject_get_int(ui_subject(f, i));
    return v < 0 ? 0 : v > UI_METER_MAX ? UI_METER_MAX : v;
}

/* The outline of broadcast i's meter, in screen coordinates. */
static void bar_area(lv_obj_t *bridge, int i, lv_area_t *bar)
{
    lv_area_t a;
    lv_obj_get_coords(bridge, &a);
    int32_t col_w = (lv_area_get_width(&a) - SCALE_W) / UI_NB;
    int32_t x = a.x1 + SCALE_W + col_w * i + (col_w - BAR_W) / 2;
    *bar = (lv_area_t){x, a.y1 + INSET_Y, x + BAR_W - 1, a.y2 - INSET_Y};
}

/* y of meter value v (0..UI_METER_MAX) inside `in` */
static int32_t value_y(const lv_area_t *in, int32_t v)
{
    return in->y2 + 1 - (int32_t)((int64_t)lv_area_get_height(in) * v / UI_METER_MAX);
}

/* Draw only the parts inside the area being redrawn: the panel redraws in bands of 80 lines, and
 * LVGL would queue a draw task for every part of the bridge in every band. */
static bool in_clip(lv_layer_t *layer, const lv_area_t *a)
{
    const lv_area_t *c = &layer->_clip_area;
    return a->x1 <= c->x2 && a->x2 >= c->x1 && a->y1 <= c->y2 && a->y2 >= c->y1;
}

static void fill(lv_layer_t *layer, lv_draw_fill_dsc_t *f, int32_t x1, int32_t y1, int32_t x2, int32_t y2)
{
    lv_area_t r = {x1, y1, x2, y2};
    if (in_clip(layer, &r)) {
        lv_draw_fill(layer, f, &r);
    }
}

static void draw_scale(lv_layer_t *layer, const lv_area_t *a, const ui_tokens_t *tk)
{
    static const char *const db[] = {"0", "-10", "-20", "-30", "-40", "-50", "-60"};
    int32_t top = a->y1 + INSET_Y, span = lv_area_get_height(a) - 2 * INSET_Y - 1;
    int32_t spine = a->x1 + SPINE_X, lh = lv_font_get_line_height(tk->font_m);

    lv_draw_fill_dsc_t f;
    lv_draw_fill_dsc_init(&f);
    lv_draw_label_dsc_t t;
    lv_draw_label_dsc_init(&t);
    t.font = tk->font_m;
    t.color = lv_color_hex(tk->dim);
    t.align = LV_TEXT_ALIGN_RIGHT;
    t.text_static = 1;

    f.color = lv_color_hex(tk->line);
    fill(layer, &f, spine, top, spine, top + span);
    f.color = lv_color_hex(tk->level[UI_LEVEL_WARN]);
    fill(layer, &f, spine - 1, top, spine, top + span * WARN_DB / 60);

    for (int k = 0; k <= 12; k++) { /* a tick every 5 dB, long with a label every 10 dB */
        int32_t y = top + span * k / 12;
        bool major = k % 2 == 0;
        f.color = lv_color_hex(major ? tk->dim : tk->line);
        fill(layer, &f, spine - (major ? 10 : 5), y, spine - 1, y);
        if (major) {
            t.text = db[k / 2];
            lv_area_t ta = {a->x1, y - lh / 2, spine - 16, y - lh / 2 + lh - 1};
            if (in_clip(layer, &ta)) {
                lv_draw_label(layer, &t, &ta);
            }
            f.color = lv_color_hex(tk->line); /* the guide line behind the meters */
            f.opa = LV_OPA_60;
            fill(layer, &f, a->x1 + SCALE_W, y, a->x2, y);
            f.opa = LV_OPA_COVER;
        }
    }
}

static void draw_meter(lv_layer_t *layer, lv_obj_t *bridge, int col, const ui_tokens_t *tk)
{
    const bridge_t *bd = lv_obj_get_user_data(bridge); /* the broadcasts' or a page of phone streams' */
    const ui_stream_fields_t *fs = bd->fs;
    int i = bd->base + col;
    lv_area_t bar, in;
    bar_area(bridge, col, &bar);
    if (!in_clip(layer, &bar) || (fs->finding == UI_FIELDS && !lv_subject_get_int(ui_subject(fs->listed, i)))) {
        return; /* an empty entry of a phone page: no meter */
    }
    in = bar;
    lv_area_increase(&in, -2, -2); /* a dark hairline between outline and light */

    lv_draw_border_dsc_t b;
    lv_draw_border_dsc_init(&b);
    b.color = lv_color_hex(tk->line);
    b.width = 1;
    lv_draw_border(layer, &b, &bar);

    int32_t rms = meter_value(fs->meter_rms, i), peak = meter_value(fs->meter_peak, i);
    int32_t v = lv_subject_get_int(ui_subject(fs->meter_level, i));
    int lvl = v < 0 ? 0 : v >= UI_LEVELS ? UI_LEVELS - 1 : (int)v;
    int32_t y = value_y(&in, rms);

    lv_draw_fill_dsc_t f;
    lv_draw_fill_dsc_init(&f);
    if (y > in.y1) {
        f.color = lv_color_hex(tk->track);
        fill(layer, &f, in.x1, in.y1, in.x2, y - 1);
    }
    if (y <= in.y2) {
        /* The gradient belongs to the scale, not to the bar: its top colour is the one at this level. */
        lv_color_t hi = lv_color_hex(k_meter[lvl][0]), lo = lv_color_hex(k_meter[lvl][1]);
        f.grad.dir = LV_GRAD_DIR_VER;
        f.grad.stops_count = 2;
        f.grad.stops[0].color = lv_color_mix(hi, lo, (uint8_t)(255 * rms / UI_METER_MAX));
        f.grad.stops[0].opa = LV_OPA_COVER;
        f.grad.stops[0].frac = 0;
        f.grad.stops[1].color = lo;
        f.grad.stops[1].opa = LV_OPA_COVER;
        f.grad.stops[1].frac = 255;
        fill(layer, &f, in.x1, y, in.x2, in.y2);
        f.grad.dir = LV_GRAD_DIR_NONE;
    }
    if (peak > 0) {
        int32_t py = value_y(&in, peak);
        py = py < in.y1 ? in.y1 : py > in.y2 - 1 ? in.y2 - 1 : py;
        f.color = lv_color_hex(HIFI_PEAK);
        fill(layer, &f, in.x1, py, in.x2, py + 1);
    }
}

static void bridge_draw(lv_event_t *e)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *bridge = lv_event_get_current_target_obj(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(bridge, &a);
    draw_scale(layer, &a, tk);
    for (int i = 0; i < UI_NB; i++) {
        draw_meter(layer, bridge, i, tk);
    }
}

/* A meter's value, peak or colour changed, or its stream came or went: redraw only that meter. user_data: the
 * column. */
static void meter_observer(lv_observer_t *o, lv_subject_t *s)
{
    lv_obj_t *bridge = lv_observer_get_target_obj(o);
    lv_area_t bar;
    bar_area(bridge, (int)(uintptr_t)lv_observer_get_user_data(o), &bar);
    lv_obj_invalidate_area(bridge, &bar);
}

/* ---- now playing (ADR-0017): built while a Show Player reports, above the meters ---- */

static lv_obj_t *s_np; /* the strip, NULL while none is built */

static void np_deleted(lv_event_t *e)
{
    s_np = NULL;
}

static void np_build(lv_obj_t *page, const ui_tokens_t *tk)
{
    static int32_t cols[] = {NP_STATE_W, LV_GRID_FR(1), NP_BIG_W, LV_GRID_TEMPLATE_LAST};
    static int32_t rows[] = {LV_GRID_CONTENT, LV_GRID_CONTENT, NP_BAR_H, LV_GRID_TEMPLATE_LAST};
    static uint32_t text_map[UI_LEVELS], info_map[UI_LEVELS], big_map[UI_LEVELS], bar_map[UI_LEVELS];
    for (int l = 0; l < UI_LEVELS; l++) { /* greyed while stale; the info line and the big time warn */
        text_map[l] = l == UI_LEVEL_NEUTRAL ? tk->dim : tk->text;
        info_map[l] = l >= UI_LEVEL_WARN ? tk->level_text[l] : tk->dim;
        big_map[l] = l >= UI_LEVEL_WARN ? tk->level_text[l] : text_map[l];
        bar_map[l] = l == UI_LEVEL_NEUTRAL ? tk->dim : HIFI_CYAN;
    }

    lv_obj_t *s = s_np = lv_obj_create(page);
    lv_obj_remove_style_all(s);
    lv_obj_add_event_cb(s, np_deleted, LV_EVENT_DELETE, NULL);
    lv_obj_set_grid_cell(s, LV_GRID_ALIGN_STRETCH, 0, 1 + UI_NB, LV_GRID_ALIGN_STRETCH, 0, 1);
    lv_obj_set_style_border_width(s, 1, 0);
    lv_obj_set_style_border_color(s, lv_color_hex(tk->line), 0);
    lv_obj_set_style_radius(s, tk->radius, 0);
    lv_obj_set_style_pad_hor(s, 20, 0);
    lv_obj_set_style_pad_top(s, 8, 0);
    lv_obj_set_style_pad_bottom(s, 10, 0);
    lv_obj_set_style_pad_column(s, 20, 0);
    lv_obj_set_style_pad_row(s, 2, 0);
    lv_obj_set_layout(s, LV_LAYOUT_GRID);
    lv_obj_set_grid_dsc_array(s, cols, rows);
    lv_obj_set_scrollable(s, false);

    lv_obj_t *pill = hifi_pill(s, UI_NP_STATE, UI_NP_STATE_LEVEL, 0);
    lv_obj_set_grid_cell(pill, LV_GRID_ALIGN_START, 0, 1, LV_GRID_ALIGN_CENTER, 0, 1);
    lv_obj_t *tc = ui_label(s, tk->font_m, tk->dim, "");
    lv_obj_set_grid_cell(tc, LV_GRID_ALIGN_START, 0, 1, LV_GRID_ALIGN_CENTER, 1, 1);
    lv_obj_set_style_text_letter_space(tc, 1, 0);
    lv_obj_set_style_pad_left(tc, 4, 0);
    ui_bind_text(tc, UI_NP_TIME, 0, NULL);

    lv_obj_t *title = ui_label(s, tk->font_l, tk->text, "");
    lv_obj_set_grid_cell(title, LV_GRID_ALIGN_STRETCH, 1, 1, LV_GRID_ALIGN_CENTER, 0, 1);
    lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(title, lv_font_get_line_height(tk->font_l));
    ui_bind_text(title, UI_NP_TITLE, 0, NULL);
    ui_bind_text_color(title, UI_NP_TEXT_LEVEL, 0, text_map);
    lv_obj_t *info = ui_label(s, tk->font_m, tk->dim, "");
    lv_obj_set_grid_cell(info, LV_GRID_ALIGN_STRETCH, 1, 1, LV_GRID_ALIGN_CENTER, 1, 1);
    lv_label_set_long_mode(info, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(info, lv_font_get_line_height(tk->font_m));
    ui_bind_text(info, UI_NP_INFO, 0, NULL);
    ui_bind_text_color(info, UI_NP_INFO_LEVEL, 0, info_map);

    lv_obj_t *right = ui_box(s, LV_FLEX_FLOW_ROW, false); /* LEFT 1:29:55, right-aligned */
    lv_obj_set_grid_cell(right, LV_GRID_ALIGN_STRETCH, 2, 1, LV_GRID_ALIGN_CENTER, 0, 2);
    lv_obj_set_height(right, LV_SIZE_CONTENT);
    lv_obj_set_flex_align(right, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(right, 14, 0);
    lv_obj_t *label = hifi_caps(right, "");
    ui_bind_text(label, UI_NP_BIG_LABEL, 0, NULL);
    lv_obj_t *big = ui_label(right, tk->font_xl, tk->text, "");
    ui_bind_text(big, UI_NP_BIG, 0, NULL);
    ui_bind_text_color(big, UI_NP_BIG_LEVEL, 0, big_map);

    lv_obj_t *bar = lv_bar_create(s); /* how far the film is: of its out point, else of its length */
    lv_obj_set_grid_cell(bar, LV_GRID_ALIGN_STRETCH, 0, 3, LV_GRID_ALIGN_END, 2, 1);
    lv_obj_set_height(bar, NP_BAR_H);
    lv_bar_set_range(bar, 0, 1000);
    lv_obj_set_style_radius(bar, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, 0, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(bar, lv_color_hex(tk->track), LV_PART_MAIN);
    ui_bind_bar(bar, UI_NP_PROGRESS, 0);
    ui_bind_visible(bar, UI_NP_PROGRESS_SHOWN, 0);
    ui_bind_indicator(bar, UI_NP_TEXT_LEVEL, 0, bar_map);
}

/* The page's grid and the meters' height (rows[3]): computed in hifi_show_page(). */
static int32_t s_rows[] = {0, ROW_PILL, ROW_LAMP, 0, ROW_RMS, ROW_NOTE, ROW_NAME, ROW_PROG, LV_GRID_TEMPLATE_LAST};
static int32_t s_meter_h;

/* A player starts or stops reporting: the strip comes or goes, and the meters give up or take back its
 * height. Without a player the page is as it always was. target: the meter bridge (deleted with the
 * page, and with it this observer). */
static void np_observer(lv_observer_t *o, lv_subject_t *subj)
{
    static const int32_t cols[] = {SCALE_W, LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1),
                                   LV_GRID_TEMPLATE_LAST};
    lv_obj_t *page = lv_obj_get_parent(lv_observer_get_target_obj(o));
    bool shown = lv_subject_get_int(subj) != 0;
    if (shown && s_np == NULL) {
        np_build(page, ui_kit_tokens());
    } else if (!shown && s_np != NULL) {
        lv_obj_delete(s_np);
    }
    s_rows[0] = shown ? ROW_NP : 0;
    s_rows[3] = s_meter_h - s_rows[0];
    lv_obj_set_grid_dsc_array(page, cols, s_rows);
}

/* ---- the rows around it ---- */

/* A lamp: lit in `user_data`'s colours while the int field is not 0. */
typedef struct {
    uint32_t on_dot, on_text;
} lamp_colors_t;

static void lamp_observer(lv_observer_t *o, lv_subject_t *s)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    const lamp_colors_t *c = lv_observer_get_user_data(o);
    lv_obj_t *l = lv_observer_get_target_obj(o);
    bool on = lv_subject_get_int(s) != 0;
    hifi_led_set(l, on ? c->on_dot : tk->line, on);
    lv_obj_set_style_text_color(l, lv_color_hex(on ? c->on_text : tk->level[UI_LEVEL_NEUTRAL]), 0);
}

static lv_obj_t *lamp(lv_obj_t *parent, const char *text, ui_field_t f, int i, const lamp_colors_t *c)
{
    lv_obj_t *l = hifi_led(parent, ui_kit_tokens()->font_m, ui_kit_tokens()->dim, text);
    lv_obj_set_style_text_letter_space(l, 1, 0);
    lv_subject_add_observer_obj(ui_subject(f, i), lamp_observer, l, (void *)c);
    return l;
}

/* A tap on a lit ROUTE lamp: the channel router, with the broadcast's picker and its finding. */
static void on_route_lamp(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (ui_get_int(UI_BC_FINDING, i)) {
        ui_route_show(i);
    }
}

static lv_obj_t *centered_label(lv_obj_t *page, const lv_font_t *font, uint32_t color, int col, int row)
{
    lv_obj_t *l = ui_label(page, font, color, "");
    lv_obj_set_grid_cell(l, LV_GRID_ALIGN_STRETCH, col, 1, LV_GRID_ALIGN_CENTER, row, 1);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(l, lv_font_get_line_height(font));
    return l;
}

/* The film audio plan's line (ADR-0025) over the PHONE ONLY pages: "6 phone streams - 96 kbit/s (by stream
 * count); 4 by the hub, 2 by the laptop.", coloured by its level, then its warning. */
static void plan_line(lv_obj_t *page, const ui_tokens_t *tk)
{
    static uint32_t text_map[UI_LEVELS], note_map[UI_LEVELS];
    for (int l = 0; l < UI_LEVELS; l++) {
        text_map[l] = l >= UI_LEVEL_WARN ? tk->level_text[l] : tk->dim;
        note_map[l] = l == UI_LEVEL_ERROR ? tk->level_text[l] : tk->level_text[UI_LEVEL_WARN];
    }
    lv_obj_t *r = ui_box(page, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_grid_cell(r, LV_GRID_ALIGN_STRETCH, 0, 1 + UI_NB, LV_GRID_ALIGN_CENTER, 0, 1);
    lv_obj_set_height(r, LV_SIZE_CONTENT);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(r, 16, 0);
    lv_obj_t *line = ui_label(r, tk->font_m, tk->dim, "");
    lv_obj_set_style_max_width(line, lv_pct(100), 0); /* the warning gets what is left, or nothing */
    lv_label_set_long_mode(line, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(line, lv_font_get_line_height(tk->font_m));
    ui_bind_text(line, UI_PLAN_TEXT, 0, NULL);
    ui_bind_text_color(line, UI_PLAN_LEVEL, 0, text_map);
    lv_obj_t *note = ui_label(r, tk->font_m, tk->level_text[UI_LEVEL_WARN], "");
    lv_obj_set_flex_grow(note, 1);
    lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_height(note, lv_font_get_line_height(tk->font_m));
    ui_bind_text(note, UI_PLAN_NOTE, 0, NULL);
    ui_bind_text_color(note, UI_PLAN_LEVEL, 0, note_map);
    ui_bind_visible(note, UI_PLAN_NOTE_SHOWN, 0);
}

/* The page's grid: the now-playing strip (row 0, SHOW only) or the plan's line (row 0, PHONE ONLY), pill,
 * lamps, the meters, RMS, note, name, program info. Row 0 is there with height 0 without either: the page's
 * top padding gives back its row gap, so the page is as before. */
static void meters_page(lv_obj_t *page, const ui_tokens_t *tk, const bridge_t *bd)
{
    const ui_stream_fields_t *fs = bd->fs;
    static const lamp_colors_t clip = {0xFF5468, 0xFF7B8A}, silent = {0xF2B84B, 0xFFCA6E},
                               route = {0xF2B84B, 0xFFCA6E};
    /* The meters take what the other rows leave: 284 px on the 7" panel, 364 px on the 10.1"; while a
     * Show Player reports, the now-playing strip in row 0 takes ROW_NP of it (SHOW). */
    int32_t page_h = lv_display_get_vertical_resolution(lv_obj_get_display(page)) - HIFI_TOP_H - HIFI_BOTTOM_H -
                     2 * HIFI_PAGE_Y;
    s_meter_h = page_h - (ROW_PILL + ROW_LAMP + ROW_RMS + ROW_NOTE + ROW_NAME + ROW_PROG) - 6 * ROW_GAP;
    lv_obj_set_layout(page, LV_LAYOUT_GRID);
    lv_obj_set_style_pad_row(page, ROW_GAP, 0);
    lv_obj_set_style_pad_column(page, 0, 0);
    lv_obj_set_style_pad_top(page, HIFI_PAGE_Y - ROW_GAP, 0);

    lv_obj_t *bridge = lv_obj_create(page);
    lv_obj_remove_style_all(bridge);
    lv_obj_set_user_data(bridge, (void *)bd);
    lv_obj_set_grid_cell(bridge, LV_GRID_ALIGN_STRETCH, 0, 1 + UI_NB, LV_GRID_ALIGN_STRETCH, 3, 1);
    lv_obj_add_event_cb(bridge, bridge_draw, LV_EVENT_DRAW_MAIN, NULL);
    if (fs->finding != UI_FIELDS) { /* the broadcasts: the now-playing strip comes and goes, and sets the grid */
        lv_subject_add_observer_obj(ui_subject(UI_NP_SHOWN, 0), np_observer, bridge, NULL);
    } else {
        static const int32_t cols[] = {SCALE_W, LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1), LV_GRID_FR(1),
                                       LV_GRID_TEMPLATE_LAST};
        static int32_t rows[] = {0, ROW_PILL, ROW_LAMP, 0, ROW_RMS, ROW_NOTE, ROW_NAME, ROW_PROG, LV_GRID_TEMPLATE_LAST};
        rows[0] = ui_get_int(UI_PLAN_SHOWN, 0) ? ROW_PLAN : 0; /* fixed per boot */
        rows[3] = s_meter_h - rows[0];
        lv_obj_set_grid_dsc_array(page, cols, rows);
        if (rows[0]) {
            plan_line(page, tk);
        }
    }

    /* the unit of the scale and of the numbers under the meters */
    lv_obj_t *unit = ui_label(page, tk->font_m, tk->dim, "dB");
    lv_obj_set_grid_cell(unit, LV_GRID_ALIGN_END, 0, 1, LV_GRID_ALIGN_END, 4, 1);
    lv_obj_set_style_pad_right(unit, SCALE_W - SPINE_X + 16, 0); /* under the scale labels */
    lv_obj_set_style_pad_bottom(unit, 6, 0);

    for (int c = 0; c < UI_NB; c++) {
        int col = c + 1, i = bd->base + c; /* grid column, field entry */
        lv_obj_t *pill = hifi_pill(page, fs->badge, fs->badge_level, i);
        bool slots = fs->finding == UI_FIELDS; /* a phone page: an entry without a stream is empty */
        if (slots) {
            ui_bind_visible(pill, fs->listed, i);
        }
        lv_obj_set_grid_cell(pill, LV_GRID_ALIGN_CENTER, col, 1, LV_GRID_ALIGN_CENTER, 1, 1);

        lv_obj_t *lamps = ui_box(page, LV_FLEX_FLOW_ROW, false);
        lv_obj_set_grid_cell(lamps, LV_GRID_ALIGN_CENTER, col, 1, LV_GRID_ALIGN_CENTER, 2, 1);
        lv_obj_set_size(lamps, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_gap(lamps, 12, 0);
        if (slots) {
            ui_bind_visible(lamps, fs->listed, i);
        }
        lamp(lamps, TR(COMMON_CLIP), fs->clip, i, &clip);
        lamp(lamps, TR(COMMON_SILENT), fs->silent, i, &silent);
        if (fs->finding != UI_FIELDS) {
            /* the routing check has a finding for it (a tap opens the channel router) */
            lv_obj_t *rl = lamp(lamps, TR(HIFI_LAMP_ROUTE), fs->finding, i, &route);
            lv_obj_set_clickable(rl, true);
            lv_obj_set_ext_click_area(rl, 12);
            lv_obj_add_event_cb(rl, on_route_lamp, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        } else if (!ui_get_int(UI_PLAN_SHOWN, 0)) { /* a phone-only stream: its USB route, as the ROUTE lamp */
            lv_obj_t *r = ui_label(lamps, tk->font_m, tk->dim, "");
            lv_obj_set_style_text_letter_space(r, 1, 0);
            ui_bind_text(r, fs->route, i, NULL);
        }

        const ui_field_t meter_fields[] = {fs->meter_rms, fs->meter_peak, fs->meter_level, fs->listed};
        for (size_t k = 0; k < (slots ? 4U : 3U); k++) {
            lv_subject_add_observer_obj(ui_subject(meter_fields[k], i), meter_observer, bridge, (void *)(uintptr_t)c);
        }

        lv_obj_t *val = ui_label(page, tk->font_xl, tk->text, "--");
        lv_obj_set_grid_cell(val, LV_GRID_ALIGN_CENTER, col, 1, LV_GRID_ALIGN_END, 4, 1);
        ui_bind_text(val, fs->rms_db, i, "--");

        lv_obj_t *texts[3] = {centered_label(page, tk->font_m, tk->dim, col, 5),
                              centered_label(page, tk->font_l, tk->text, col, 6),
                              centered_label(page, tk->font_m, tk->dim, col, 7)};
        ui_bind_text(texts[0], fs->meter_note, i, NULL);
        ui_bind_text(texts[1], fs->name, i, TR(COMMON_UNUSED));
        if (slots && ui_get_int(UI_PLAN_SHOWN, 0)) { /* the route and its source (the plan), coloured as it warns */
            static uint32_t source[UI_LEVELS];
            source[UI_LEVEL_NEUTRAL] = source[UI_LEVEL_OK] = tk->dim;
            source[UI_LEVEL_WARN] = tk->level_text[UI_LEVEL_WARN];
            source[UI_LEVEL_ERROR] = tk->level_text[UI_LEVEL_ERROR];
            ui_bind_text(texts[2], fs->route, i, NULL);
            ui_bind_text_color(texts[2], UI_PS_SOURCE_LEVEL, i, source);
        } else {
            ui_bind_text(texts[2], fs->program, i, NULL);
        }
        for (int k = 0; slots && k < 3; k++) {
            ui_bind_visible(texts[k], fs->listed, i);
        }
        if (slots) {
            ui_bind_visible(val, fs->listed, i);
        }
    }
}

void hifi_show_page(lv_obj_t *page, const ui_tokens_t *tk)
{
    meters_page(page, tk, &k_bridge[0]);
}

/* PHONE ONLY page k (0..2): the entries show that page's four streams. */
static void phone_page(lv_obj_t *page, const ui_tokens_t *tk, int k)
{
    ui_model_phone_page(k);
    meters_page(page, tk, &k_bridge[1]);
}

void hifi_phone_page(lv_obj_t *page, const ui_tokens_t *tk)
{
    phone_page(page, tk, 0);
}

void hifi_phone_page_2(lv_obj_t *page, const ui_tokens_t *tk)
{
    phone_page(page, tk, 1);
}

void hifi_phone_page_3(lv_obj_t *page, const ui_tokens_t *tk)
{
    phone_page(page, tk, 2);
}
