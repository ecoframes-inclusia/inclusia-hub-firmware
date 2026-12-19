/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "camera": the pages. LIVE (all broadcasts, details, and the phone-only streams of ADR-0019 in
 * this film's plan, ADR-0025, four to a page), TRANSMIT (transmitters A and B, Wi-Fi),
 * CHECKS (routing test, local listening), SETUP (show mode, profile, display, channel router). Every control is
 * wired with ui_connect(), so the show-mode locks and the 2 s holds are those of ui_actions.c.
 */
#include "camera.h"

#include "ui_route.h"
#include "ui_theme.h"

const ui_text_t camera_tab_names[CAMERA_TABS] = {UI_T_CAM_TAB_LIVE, UI_T_CAM_TAB_TRANSMIT, UI_T_CAM_TAB_CHECKS,
                                                 UI_T_CAM_TAB_SETUP};
const char *const camera_tab_icons[CAMERA_TABS] = {LV_SYMBOL_AUDIO, LV_SYMBOL_BLUETOOTH, LV_SYMBOL_EYE_OPEN,
                                                   LV_SYMBOL_SETTINGS};

#define LABEL_W 200 /* left column of label/value rows */
#define WIFI_LABEL_W 280 /* the Wi-Fi page's names column: its lines start with the stream's source */

static void page_column(lv_obj_t *page, int32_t gap)
{
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_gap(page, gap, 0);
}

static lv_obj_t *value(lv_obj_t *row, const lv_font_t *font, ui_field_t f, int i)
{
    lv_obj_t *l = ui_label(row, font, ui_kit_tokens()->text, "-");
    lv_obj_set_flex_grow(l, 1);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    ui_bind_text(l, f, i, "-");
    return l;
}

static lv_obj_t *title_row(lv_obj_t *page, const char *title, const char *sub)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *r = ui_box(page, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(r, 16, 0);
    ui_label(r, tk->font_xl, tk->text, title);
    lv_obj_t *s = ui_label(r, tk->font_l, tk->dim, sub);
    lv_obj_set_flex_grow(s, 1);
    return r;
}

static lv_obj_t *level_badge(lv_obj_t *parent, ui_field_t text, ui_field_t level, int i)
{
    lv_obj_t *b = ui_badge(parent, "-");
    lv_obj_set_style_text_font(b, ui_kit_tokens()->font_l, 0);
    ui_bind_text(b, text, i, NULL);
    ui_bind_bg(b, level, i, ui_kit_tokens()->level);
    return b;
}

static lv_obj_t *wrap_text(lv_obj_t *page, const lv_font_t *font, uint32_t color, const char *text)
{
    lv_obj_t *l = ui_label(page, font, color, text);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    return l;
}

/* ------------------------------------------------------------------------- */
/* LIVE                                                                       */
/* ------------------------------------------------------------------------- */

static void on_route_badge(lv_event_t *e)
{
    ui_route_show((int)(intptr_t)lv_event_get_user_data(e));
}

/* The film audio plan's line (ADR-0025) over the Phone only pages: "6 phone streams - 96 kbit/s ...", coloured
 * by its level, and its warning. */
static void plan_line(lv_obj_t *page, const ui_tokens_t *tk)
{
    static uint32_t text_map[UI_LEVELS], note_map[UI_LEVELS];
    for (int l = 0; l < UI_LEVELS; l++) {
        text_map[l] = l >= UI_LEVEL_WARN ? tk->level_text[l] : tk->dim;
        note_map[l] = l == UI_LEVEL_ERROR ? tk->level_text[l] : tk->level_text[UI_LEVEL_WARN];
    }
    lv_obj_t *r = ui_box(page, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(r, tk->pad, 0);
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

/* A row is drawn while its stream is listed (fs->listed): an empty one keeps its place, so the rows of a page
 * do not grow or move when a film has fewer versions. target: the row. */
static void slot_observer(lv_observer_t *o, lv_subject_t *s)
{
    lv_obj_t *row = lv_observer_get_target_obj(o);
    lv_obj_set_style_opa(row, lv_subject_get_int(s) ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
}

/* One row per stream: the broadcasts (All broadcasts) or a page of the listed phone-only streams (Phone only:
 * the entries of the page on show, ui_model_phone_page()), with the fields of `fs`: name and program info, state, a level
 * meter with CLIP and SILENT. Under the state a broadcast has its ROUTE? notice, a phone-only stream its USB
 * route and source. The row of an empty entry is not drawn; the others keep their place and height. */
static void stream_rows(lv_obj_t *page, const ui_tokens_t *tk, const ui_stream_fields_t *fs, int base)
{
    page_column(page, 8);
    if (fs->finding == UI_FIELDS && ui_get_int(UI_PLAN_SHOWN, 0)) {
        plan_line(page, tk);
    }
    for (int c = 0; c < UI_NB; c++) {
        int i = base + c;
        lv_obj_t *row = ui_box(page, LV_FLEX_FLOW_ROW, true);
        if (fs->finding == UI_FIELDS) { /* a phone page: an entry without a stream keeps its place, empty */
            lv_subject_add_observer_obj(ui_subject(fs->listed, i), slot_observer, row, NULL);
        }
        lv_obj_set_width(row, lv_pct(100));
        lv_obj_set_flex_grow(row, 1);
        lv_obj_set_style_pad_ver(row, 6, 0);
        lv_obj_set_style_pad_gap(row, 16, 0);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        lv_obj_t *who = ui_box(row, LV_FLEX_FLOW_COLUMN, false);
        /* a phone-only stream's name gets a little more room (the names follow each film); its wider badge
         * (ON PHONES) still leaves the level line on one line */
        lv_obj_set_size(who, lv_pct(fs->finding != UI_FIELDS ? 34 : 36), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_gap(who, 0, 0);
        lv_obj_t *name = ui_label(who, tk->font_xl, tk->text, "-");
        lv_obj_set_width(name, lv_pct(100));
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_height(name, lv_font_get_line_height(tk->font_xl)); /* one line, "..." when too long */
        ui_bind_text(name, fs->name, i, TR(COMMON_UNUSED));
        lv_obj_t *prog = ui_label(who, tk->font_m, tk->dim, "");
        lv_obj_set_width(prog, lv_pct(100));
        lv_label_set_long_mode(prog, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_height(prog, lv_font_get_line_height(tk->font_m));
        ui_bind_text(prog, fs->program, i, NULL);

        lv_obj_t *state = ui_box(row, LV_FLEX_FLOW_COLUMN, false); /* its state; a ROUTE? notice under it */
        lv_obj_set_size(state, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_gap(state, 6, 0);
        lv_obj_t *badge = level_badge(state, fs->badge, fs->badge_level, i);
        lv_obj_set_style_min_width(badge, 170, 0); /* grows for "configuring" */
        lv_obj_set_style_text_align(badge, LV_TEXT_ALIGN_CENTER, 0);
        if (fs->finding != UI_FIELDS) {
            lv_obj_t *route = ui_badge(state, TR(CAM_ROUTE_BADGE)); /* a routing-check finding: a tap opens the router */
            lv_obj_set_style_min_width(route, 170, 0);
            lv_obj_set_style_text_align(route, LV_TEXT_ALIGN_CENTER, 0);
            lv_obj_set_style_bg_color(route, lv_color_hex(tk->level[UI_LEVEL_WARN]), 0);
            ui_bind_visible(route, fs->finding, i);
            lv_obj_set_clickable(route, true);
            lv_obj_set_ext_click_area(route, 12);
            lv_obj_add_event_cb(route, on_route_badge, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        } else { /* a phone-only stream: its USB route and source, under its state */
            lv_obj_t *route = ui_label(state, tk->font_m, tk->dim, "");
            lv_obj_set_width(route, 170); /* "USB 5+6 · laptop: late" wraps under the badge */
            lv_label_set_long_mode(route, LV_LABEL_LONG_MODE_WRAP);
            lv_obj_set_style_text_align(route, LV_TEXT_ALIGN_CENTER, 0);
            ui_bind_text(route, fs->route, i, NULL);
        }

        lv_obj_t *meter = ui_box(row, LV_FLEX_FLOW_COLUMN, false);
        lv_obj_set_height(meter, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(meter, 1);
        lv_obj_set_style_pad_gap(meter, 4, 0);
        lv_obj_t *rms = lv_bar_create(meter);
        lv_obj_set_size(rms, lv_pct(100), 30);
        lv_obj_t *peak = lv_bar_create(meter);
        lv_obj_set_size(peak, lv_pct(100), 8);
        lv_obj_t *bars[2] = {rms, peak};
        for (int k = 0; k < 2; k++) {
            lv_bar_set_range(bars[k], 0, UI_METER_MAX);
            lv_obj_set_style_bg_color(bars[k], lv_color_hex(tk->track), LV_PART_MAIN);
            lv_obj_set_style_bg_color(bars[k], lv_color_hex(tk->level[UI_LEVEL_OK]), LV_PART_INDICATOR);
            lv_obj_set_style_radius(bars[k], 4, LV_PART_MAIN);
            lv_obj_set_style_radius(bars[k], 4, LV_PART_INDICATOR);
        }
        lv_obj_set_style_bg_color(peak, lv_color_hex(tk->dim), LV_PART_INDICATOR);
        ui_bind_bar(rms, fs->meter_rms, i);
        ui_bind_indicator(rms, fs->meter_level, i, tk->level);
        ui_bind_bar(peak, fs->meter_peak, i);

        lv_obj_t *lvl = ui_box(meter, LV_FLEX_FLOW_ROW, false);
        lv_obj_set_size(lvl, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_min_height(lvl, 32, 0); /* CLIP / SILENT appear without a jump */
        lv_obj_set_flex_align(lvl, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_t *text = ui_label(lvl, tk->font_m, tk->dim, "-");
        lv_obj_set_flex_grow(text, 1);
        ui_bind_text(text, fs->level_text, i, NULL);
        lv_obj_t *clip = ui_badge(lvl, TR(COMMON_CLIP));
        lv_obj_set_style_bg_color(clip, lv_color_hex(tk->level[UI_LEVEL_ERROR]), 0);
        ui_bind_visible(clip, fs->clip, i);
        lv_obj_t *silent = ui_badge(lvl, TR(COMMON_SILENT));
        lv_obj_set_style_bg_color(silent, lv_color_hex(tk->level[UI_LEVEL_WARN]), 0);
        ui_bind_visible(silent, fs->silent, i);
    }
}

static void live_all(lv_obj_t *page, const ui_tokens_t *tk)
{
    stream_rows(page, tk, &ui_bc_fields, 0);
}

/* The phone-only streams of this film's plan (ADR-0019, ADR-0025; [phone.1..12], the hub's streams 5..16),
 * four to a page: as All broadcasts, their state on the phones (ON PHONES, WAITING, QUIET, OVERLOAD), their
 * USB route and source, and the plan's line over them. In the LIVE tab only as many pages as the plan fills
 * (camera.c). */
static void live_phones(lv_obj_t *page, const ui_tokens_t *tk)
{
    stream_rows(page, tk, &ui_ps_fields, ui_model_phone_page(0));
}

static void live_phones_2(lv_obj_t *page, const ui_tokens_t *tk)
{
    stream_rows(page, tk, &ui_ps_fields, ui_model_phone_page(1));
}

static void live_phones_3(lv_obj_t *page, const ui_tokens_t *tk)
{
    stream_rows(page, tk, &ui_ps_fields, ui_model_phone_page(2));
}

static lv_obj_t *cell(lv_obj_t *row, int32_t pct, const lv_font_t *font, uint32_t color, const char *text)
{
    lv_obj_t *l = ui_label(row, font, color, text);
    lv_obj_set_width(l, lv_pct(pct));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    return l;
}

static void live_details(lv_obj_t *page, const ui_tokens_t *tk)
{
    static uint32_t changed[UI_LEVELS]; /* by UI_BC_ROUTE_CHANGED: 0 text, 1 amber */
    changed[0] = tk->text;
    changed[1] = changed[2] = changed[3] = tk->level_text[UI_LEVEL_WARN];
    static const int32_t w[5] = {29, 10, 33, 12, 12};
    page_column(page, 6);
    lv_obj_t *head = ui_box(page, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(head, tk->pad, 0);
    static const ui_text_t names[5] = {UI_T_CAM_COL_BROADCAST, UI_T_CAM_COL_LANG, UI_T_CAM_COL_PROGRAM,
                                       UI_T_CAM_COL_MODULE, UI_T_CAM_COL_LAPTOP};
    for (int k = 0; k < 5; k++) {
        cell(head, w[k], tk->font_m, tk->dim, ui_text(names[k]));
    }
    for (int i = 0; i < UI_NB; i++) {
        lv_obj_t *row = ui_box(page, LV_FLEX_FLOW_ROW, true);
        lv_obj_set_width(row, lv_pct(100));
        lv_obj_set_flex_grow(row, 1);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        ui_bind_visible(row, UI_BC_ENABLED, i); /* only what is on air (ADR-0025 point 6) */
        ui_bind_text(cell(row, w[0], tk->font_l, tk->text, "-"), UI_BC_NAME, i, TR(COMMON_UNUSED));
        ui_bind_text(cell(row, w[1], tk->font_l, tk->text, "-"), UI_BC_LANG, i, "-");
        ui_bind_text(cell(row, w[2], tk->font_m, tk->text, "-"), UI_BC_PROGRAM, i, "-");
        ui_bind_text(cell(row, w[3], tk->font_l, tk->text, "-"), UI_BC_BOARD_TEXT, i, "-");
        lv_obj_t *src = cell(row, w[4], tk->font_l, tk->text, "-");
        ui_bind_text(src, UI_BC_ROUTE, i, "-"); /* live route; amber when it is not the profile's */
        ui_bind_text_color(src, UI_BC_ROUTE_CHANGED, i, changed);
    }
}

/* ------------------------------------------------------------------------- */
/* TRANSMIT                                                                   */
/* ------------------------------------------------------------------------- */

static void transmitter(lv_obj_t *page, int link)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    page_column(page, 6);
    lv_obj_t *t = title_row(page, link ? TR(COMMON_TRANSMITTER_B) : TR(COMMON_TRANSMITTER_A), TR(CAM_TX_SUB));
    level_badge(t, UI_TX_BADGE, UI_TX_LEVEL, link);
    static const struct {
        ui_text_t label;
        ui_field_t field;
    } rows[] = {{UI_T_CAM_TX_LINK, UI_TX_LINK},   {UI_T_CAM_TX_FIRMWARE, UI_TX_FIRMWARE},
                {UI_T_CAM_TX_BLUETOOTH, UI_TX_BT}, {UI_T_CAM_TX_INPUT, UI_TX_INPUT},
                {UI_T_CAM_TX_CLOCK, UI_TX_RATES},  {UI_T_CAM_TX_CPU, UI_TX_CPU},
                {UI_T_CAM_TX_SLOTS, UI_TX_SLOTS},  {UI_T_CAM_TX_EVENT, UI_TX_EVENT}};
    for (size_t k = 0; k < sizeof rows / sizeof rows[0]; k++) {
        value(camera_row(page, ui_text(rows[k].label), LABEL_W), tk->font_l, rows[k].field, link);
    }
}

static void transmit_1(lv_obj_t *page, const ui_tokens_t *tk)
{
    transmitter(page, 0);
}

static void transmit_2(lv_obj_t *page, const ui_tokens_t *tk)
{
    transmitter(page, 1);
}

static void transmit_wifi(lv_obj_t *page, const ui_tokens_t *tk)
{
    page_column(page, 6); /* 10 before the plan's row (ADR-0025): every row still fits the 7" panel in Greek */
    lv_obj_t *t = title_row(page, TR(COMMON_WIFI), TR(CAM_WIFI_SUB));
    level_badge(t, UI_MCAST_STATE, UI_MCAST_LEVEL, 0);
    lv_label_bind_text(ui_label(camera_row(page, TR(CAM_WIFI_DROPPED), WIFI_LABEL_W), tk->font_l, tk->text, "-"),
                       ui_subject(UI_MCAST_DROPPED, 0), "%d");
    static uint32_t phones[UI_LEVELS], source[UI_LEVELS], alarm[UI_LEVELS]; /* text, amber, red */
    phones[UI_LEVEL_NEUTRAL] = phones[UI_LEVEL_OK] = source[UI_LEVEL_NEUTRAL] = source[UI_LEVEL_OK] = tk->text;
    phones[UI_LEVEL_WARN] = phones[UI_LEVEL_ERROR] = source[UI_LEVEL_WARN] = tk->level_text[UI_LEVEL_WARN];
    source[UI_LEVEL_ERROR] = alarm[UI_LEVEL_ERROR] = tk->level_text[UI_LEVEL_ERROR];
    alarm[UI_LEVEL_NEUTRAL] = alarm[UI_LEVEL_OK] = alarm[UI_LEVEL_WARN] = tk->level_text[UI_LEVEL_WARN];
    for (int i = 0; i < UI_NB; i++) { /* the broadcasts' streams; none for an unused broadcast */
        lv_obj_t *r = ui_box(page, LV_FLEX_FLOW_ROW, false);
        lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_t *n = ui_label(r, tk->font_l, tk->dim, "-");
        lv_obj_set_width(n, WIFI_LABEL_W);
        ui_bind_text(n, UI_BC_NAME, i, TR(COMMON_UNUSED));
        /* its source (the film audio plan), then pkt/s, errors and, with direct copies on, its phones */
        ui_bind_text_color(value(r, tk->font_l, UI_BC_MCAST, i), UI_BC_MCAST_LEVEL, i, source);
        ui_bind_visible(r, UI_BC_ENABLED, i);
    }
    /* The film audio plan (ADR-0025): its line and its warning (the profile's keys are on SETUP 2). No row
     * without it. */
    if (ui_get_int(UI_PLAN_SHOWN, 0)) {
        lv_obj_t *r = ui_box(page, LV_FLEX_FLOW_ROW, false);
        lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_width(ui_label(r, tk->font_l, tk->dim, TR(CAM_WIFI_PLAN)), WIFI_LABEL_W);
        lv_obj_t *col = ui_box(r, LV_FLEX_FLOW_COLUMN, false);
        lv_obj_set_height(col, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_style_pad_gap(col, 2, 0);
        lv_obj_t *line = wrap_text(col, tk->font_m, tk->text, "-"); /* a sentence: the smaller font */
        ui_bind_text(line, UI_PLAN_TEXT, 0, "-");
        ui_bind_text_color(line, UI_PLAN_LEVEL, 0, source);
        lv_obj_t *note = wrap_text(col, tk->font_m, tk->level_text[UI_LEVEL_WARN], "");
        ui_bind_text(note, UI_PLAN_NOTE, 0, NULL);
        ui_bind_text_color(note, UI_PLAN_LEVEL, 0, alarm);
        ui_bind_visible(note, UI_PLAN_NOTE_SHOWN, 0);
    }
    /* The phone-only streams (ADR-0019) in one line, their own page being LIVE 3; amber while one waits.
     * No row while the profile has none. */
    lv_obj_t *r = ui_box(page, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_width(ui_label(r, tk->font_l, tk->dim, TR(CAM_WIFI_PHONE_ONLY)), WIFI_LABEL_W);
    ui_bind_text_color(value(r, tk->font_l, UI_PS_SUMMARY, 0), UI_PS_SUMMARY_LEVEL, 0, phones);
    ui_bind_visible(r, UI_PS_SHOWN, 0);
    /* Direct copies on (ADR-0014): all phones listening, of the hub's cap; amber while the hub is full
     * and refuses phones. No row while they are off. */
    r = ui_box(page, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_width(ui_label(r, tk->font_l, tk->dim, TR(CAM_WIFI_PHONES)), WIFI_LABEL_W);
    ui_bind_text_color(value(r, tk->font_l, UI_DIRECT_TEXT, 0), UI_DIRECT_LEVEL, 0, phones);
    ui_bind_visible(r, UI_DIRECT_ON, 0);
    /* The setting behind it (control.ini [direct] or the build's), and refused values as a warning. */
    r = ui_box(page, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_width(ui_label(r, tk->font_l, tk->dim, TR(CAM_WIFI_COPIES)), WIFI_LABEL_W);
    lv_obj_t *set = ui_box(r, LV_FLEX_FLOW_COLUMN, false);
    lv_obj_set_height(set, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(set, 1);
    lv_obj_set_style_pad_gap(set, 4, 0);
    ui_bind_text(wrap_text(set, tk->font_l, tk->text, "-"), UI_DIRECT_SETTING, 0, "-");
    lv_obj_t *note = wrap_text(set, tk->font_m, tk->level_text[UI_LEVEL_WARN], "");
    ui_bind_text(note, UI_DIRECT_SETTING_NOTE, 0, NULL);
    ui_bind_visible(note, UI_DIRECT_SETTING_NOTE_SHOWN, 0);
    ui_bind_visible(r, UI_DIRECT_SETTING_SHOWN, 0);
}

/* ------------------------------------------------------------------------- */
/* CHECKS                                                                     */
/* ------------------------------------------------------------------------- */

static void routing_label(lv_observer_t *o, lv_subject_t *s)
{
    lv_label_set_text(lv_observer_get_target_obj(o), lv_subject_get_int(s) ? TR(COMMON_ROUTING_ON) : TR(CAM_ROUTING_OFF));
}

static void checks_routing(lv_obj_t *page, const ui_tokens_t *tk)
{
    page_column(page, 24);
    wrap_text(page, tk->font_l, tk->text, TR(CAM_ROUTING_TEXT));
    lv_obj_t *b = camera_big_button(page, "", tk->level[UI_LEVEL_NEUTRAL], 620, 120);
    lv_obj_set_checkable(b, true);
    lv_obj_set_style_bg_color(b, lv_color_hex(tk->level[UI_LEVEL_WARN]), LV_STATE_CHECKED);
    lv_subject_add_observer_obj(ui_subject(UI_ROUTING_TEST, 0), routing_label, lv_obj_get_child(b, 0), NULL);
    ui_connect(b, UI_ACT_ROUTING_TEST);
}

/* A row of big buttons, one checked (also the channel router's picker). */
static void style_segments(lv_obj_t *m, int32_t h)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_set_size(m, lv_pct(100), h);
    lv_obj_set_style_text_font(m, tk->font_l, 0);
    lv_obj_set_style_bg_opa(m, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(m, 0, 0);
    lv_obj_set_style_pad_all(m, 0, 0);
    lv_obj_set_style_pad_gap(m, 12, 0);
    lv_obj_set_style_bg_color(m, lv_color_hex(tk->control), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(m, lv_color_hex(tk->primary), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(m, lv_color_hex(tk->text), LV_PART_ITEMS);
    lv_obj_set_style_radius(m, tk->radius, LV_PART_ITEMS);
}

static lv_obj_t *segments(lv_obj_t *parent, const char *const *map, int32_t h)
{
    lv_obj_t *m = lv_buttonmatrix_create(parent);
    lv_buttonmatrix_set_map(m, map);
    style_segments(m, h);
    return m;
}

/* A label / value row with a slider for action `a` (min..100) and its percentage (field `f`). */
static void slider_row(lv_obj_t *page, const char *label, int32_t min, ui_action_t a, ui_field_t f)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *r = camera_row(page, label, LABEL_W);
    lv_obj_set_style_pad_gap(r, 32, 0);
    lv_obj_t *s = lv_slider_create(r);
    lv_slider_set_range(s, min, 100);
    lv_obj_set_size(s, lv_pct(55), 28);
    lv_obj_set_style_pad_all(s, 14, LV_PART_KNOB); /* a knob big enough for a finger */
    lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    ui_connect(s, a);
    lv_label_bind_text(ui_label(r, tk->font_l, tk->text, "-"), ui_subject(f, 0), "%d %%");
}

static void checks_listen(lv_obj_t *page, const ui_tokens_t *tk)
{
    int n = (int)ui_get_int(UI_USB_CHANNELS, 0);
    bool eight = n == 8;
    bool bc = ui_action_available(UI_ACT_MONITOR_BC); /* the hub can play a broadcast as sent */
    page_column(page, 20);
    wrap_text(page, tk->font_l, tk->text, bc ? TR(COMMON_LISTEN_INTRO_BC) : TR(COMMON_LISTEN_INTRO));
    lv_obj_t *note = wrap_text(page, tk->font_m, tk->level_text[UI_LEVEL_WARN], ""); /* e.g. no speaker */
    ui_bind_text(note, UI_MONITOR_NOTE, 0, NULL);
    ui_bind_visible(note, UI_MONITOR_NOTE_SHOWN, 0);
    lv_obj_t *m = segments(page, ui_listen_map(n), n > 8 ? 2 * 62 + 12 : 120); /* 16 channels: two rows */
    if (eight) { /* two lines: "USB 3" over "L of 3+4" */
        lv_obj_set_style_text_font(m, tk->font_m, LV_PART_ITEMS);
        lv_obj_set_style_text_align(m, LV_TEXT_ALIGN_CENTER, LV_PART_ITEMS);
    }
    ui_connect(m, UI_ACT_MONITOR);
    for (int i = 0; i < UI_NB; i++) {
        lv_obj_t *r = ui_box(page, LV_FLEX_FLOW_ROW, false);
        lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_gap(r, 16, 0);
        lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_t *ch = ui_label(r, tk->font_l, tk->dim, "-");
        lv_obj_set_width(ch, 160);
        ui_bind_text(ch, UI_BC_ROUTE, i, "-"); /* the channel(s) it plays now */
        lv_obj_t *name = ui_label(r, tk->font_l, tk->text, "-");
        ui_bind_text(name, UI_BC_NAME, i, TR(COMMON_UNUSED));
        if (bc) { /* a tap: hear the broadcast as its listeners do */
            lv_obj_set_flex_grow(name, 1);
            lv_obj_t *on = ui_badge(r, TR(COMMON_LISTENING));
            lv_obj_set_style_bg_color(on, lv_color_hex(tk->primary), 0);
            ui_bind_visible(on, UI_BC_LISTEN, i);
            lv_obj_set_style_radius(r, tk->radius, 0);
            lv_obj_set_style_bg_color(r, lv_color_hex(tk->control), LV_STATE_PRESSED);
            lv_obj_set_style_bg_opa(r, LV_OPA_COVER, LV_STATE_PRESSED);
            lv_obj_set_clickable(r, true);
            ui_connect_index(r, UI_ACT_MONITOR_BC, i);
        }
    }
    if (ui_action_available(UI_ACT_MONITOR_VOLUME)) { /* also in show mode, like the brightness */
        slider_row(page, TR(CAM_VOLUME), 0, UI_ACT_MONITOR_VOLUME, UI_MONITOR_VOLUME);
    }
}

/* ------------------------------------------------------------------------- */
/* SETUP                                                                      */
/* ------------------------------------------------------------------------- */

static void mode_line(lv_observer_t *o, lv_subject_t *s)
{
    lv_obj_t *l = lv_observer_get_target_obj(o);
    bool show = lv_subject_get_int(s) != 0;
    lv_label_set_text(l, show ? TR(CAM_MODE_LINE_SHOW) : TR(CAM_MODE_LINE_SETUP));
    lv_obj_set_style_text_color(l, lv_color_hex(ui_kit_tokens()->level_text[show ? UI_LEVEL_ERROR : UI_LEVEL_OK]),
                                0);
}

static void setup_show(lv_obj_t *page, const ui_tokens_t *tk)
{
    page_column(page, 24);
    lv_obj_t *state = ui_label(page, tk->font_xl, tk->text, "-");
    lv_subject_add_observer_obj(ui_subject(UI_SHOW_MODE, 0), mode_line, state, NULL);
    wrap_text(page, tk->font_l, tk->dim, TR(CAM_SHOW_TEXT));
    lv_obj_t *r = ui_box(page, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_gap(r, 24, 0);
    ui_connect(camera_big_button(r, TR(COMMON_ENTER_SHOW), tk->level[UI_LEVEL_WARN], 440, 120), UI_ACT_SHOW_ENTER);
    ui_connect(camera_big_button(r, TR(COMMON_LEAVE_SHOW_HOLD), tk->level[UI_LEVEL_NEUTRAL], 440, 120),
               UI_ACT_SHOW_LEAVE);
}

static void setup_profile(lv_obj_t *page, const ui_tokens_t *tk)
{
    page_column(page, 18);
    value(camera_row(page, TR(CAM_PROFILE_PROFILE), LABEL_W), tk->font_xl, UI_PROFILE_NAME, 0);
    lv_label_bind_text(ui_label(camera_row(page, TR(CAM_PROFILE_DELAY), LABEL_W), tk->font_l, tk->text, "-"),
                       ui_subject(UI_PROFILE_DELAY_MS, 0), "+%d ms");
    if (ui_get_int(UI_PLAN_SHOWN, 0)) { /* the profile's film-plan keys (ADR-0025) */
        ui_bind_text(wrap_text(page, tk->font_m, tk->dim, ""), UI_PLAN_SETTING, 0, NULL);
    }
    if (ui_get_int(UI_USB_AUTO, 0)) { /* the usbauto build: which card the laptop got (ADR-0011) */
        lv_obj_t *card = ui_box(camera_row(page, TR(CAM_PROFILE_LAPTOP_USB), LABEL_W), LV_FLEX_FLOW_COLUMN, false);
        lv_obj_set_height(card, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(card, 1);
        lv_obj_set_style_pad_gap(card, 4, 0);
        ui_bind_text(wrap_text(card, tk->font_l, tk->text, "-"), UI_USB_CARD, 0, "-");
        lv_obj_t *hint = wrap_text(card, tk->font_m, tk->dim, "");
        ui_bind_text(hint, UI_USB_HINT, 0, NULL);
        ui_bind_visible(hint, UI_USB_HINT_SHOWN, 0);
    }
    wrap_text(page, tk->font_m, tk->dim, TR(CAM_PROFILE_TEXT));
    lv_obj_t *r = ui_box(page, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(r, 24, 0);
    ui_connect(camera_big_button(r, TR(CAM_PROFILE_RELOAD), tk->level[UI_LEVEL_NEUTRAL], 480, CAM_BUTTON_H),
               UI_ACT_RELOAD);
    lv_obj_t *col = ui_box(r, LV_FLEX_FLOW_COLUMN, false); /* the reload's result, and the card's state */
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_style_pad_gap(col, 4, 0);
    lv_obj_t *res = wrap_text(col, tk->font_l, tk->dim, "");
    ui_bind_text(res, UI_RELOAD_TEXT, 0, NULL);
    ui_bind_text_color(res, UI_RELOAD_LEVEL, 0, tk->level_text);
    lv_obj_t *sd = wrap_text(col, tk->font_m, tk->level_text[UI_LEVEL_WARN], ""); /* none, or read-only */
    ui_bind_text(sd, UI_CARD_NOTE, 0, NULL);
    ui_bind_visible(sd, UI_CARD_NOTE_SHOWN, 0);
}

static void setup_display(lv_obj_t *page, const ui_tokens_t *tk)
{
    page_column(page, 28);
    slider_row(page, TR(CAM_DISPLAY_BRIGHTNESS), 5, UI_ACT_BRIGHTNESS, UI_BRIGHTNESS);

    ui_label(page, tk->font_m, tk->dim, TR(CAM_DISPLAY_THEME));
    lv_obj_t *t = ui_theme_buttons(page);
    lv_obj_set_size(t, lv_pct(100), CAM_BUTTON_H);
    lv_obj_set_style_text_font(t, tk->font_l, 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(t, 0, 0);
    lv_obj_set_style_pad_all(t, 0, 0);
    lv_obj_set_style_pad_gap(t, 12, 0);
    lv_obj_set_style_bg_color(t, lv_color_hex(tk->control), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(t, lv_color_hex(tk->primary), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(t, lv_color_hex(tk->text), LV_PART_ITEMS);
    lv_obj_set_style_radius(t, tk->radius, LV_PART_ITEMS);

    /* About: the product's full name (docs/ui.md "Names on the screen") */
    ui_label(camera_row(page, TR(CAM_DISPLAY_ABOUT), LABEL_W), tk->font_l, tk->text, UI_PRODUCT_NAME);
}

/* Why the rows cannot be tapped, when they cannot: this firmware, or show mode. */
static void route_lock_note(lv_observer_t *o, lv_subject_t *s)
{
    lv_obj_t *l = lv_observer_get_target_obj(o);
    const char *t = !ui_get_int(UI_ROUTE_CHANGE, 0) ? TR(COMMON_ROUTE_LOCK_FIRMWARE)
                    : ui_get_int(UI_SHOW_MODE, 0)   ? TR(COMMON_ROUTE_LOCK_SHOW)
                                                    : "";
    lv_label_set_text(l, t);
    lv_obj_set_hidden(l, !*t);
}

/* The channel router (router-mix, ADR-0009): the source of each broadcast; a tap opens the picker. */
static void setup_router(lv_obj_t *page, const ui_tokens_t *tk)
{
    static ui_route_style_t style;
    style = (ui_route_style_t){camera_big_button, style_segments, tk->level[UI_LEVEL_NEUTRAL], tk->primary,
                               tk->level[UI_LEVEL_WARN]};
    lv_obj_t *box = ui_box(page, LV_FLEX_FLOW_COLUMN, false); /* the picker covers it; it goes with the page */
    lv_obj_set_size(box, lv_pct(100), lv_pct(100));
    lv_obj_set_style_pad_gap(box, 8, 0);
    for (int i = 0; i < UI_NB; i++) {
        lv_obj_t *row = ui_box(box, LV_FLEX_FLOW_ROW, true);
        lv_obj_set_width(row, lv_pct(100));
        lv_obj_set_flex_grow(row, 1);
        lv_obj_set_style_pad_ver(row, 4, 0);
        lv_obj_set_style_pad_gap(row, 16, 0);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_bg_color(row, lv_color_hex(tk->control), LV_STATE_PRESSED);
        lv_obj_set_clickable(row, true);
        ui_bind_text(cell(row, 32, tk->font_l, tk->text, "-"), UI_BC_NAME, i, TR(COMMON_UNUSED));
        lv_obj_t *src = ui_box(row, LV_FLEX_FLOW_COLUMN, false); /* the source, and a note under it */
        lv_obj_set_size(src, lv_pct(34), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_gap(src, 0, 0);
        ui_bind_text(cell(src, 100, tk->font_l, tk->text, "-"), UI_BC_ROUTE_TEXT, i, "-");
        lv_obj_t *note = ui_label(src, tk->font_m, tk->level_text[UI_LEVEL_WARN], "");
        lv_obj_set_width(note, lv_pct(100));
        lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_max_height(note, 2 * lv_font_get_line_height(tk->font_m), 0);
        ui_bind_text(note, UI_BC_ROUTE_NOTE, i, NULL);
        ui_bind_visible(note, UI_BC_ROUTE_NOTE_SHOWN, i);
        lv_obj_t *bar = lv_bar_create(row);
        lv_obj_set_height(bar, 20);
        lv_obj_set_flex_grow(bar, 1);
        lv_bar_set_range(bar, 0, UI_METER_MAX);
        lv_obj_set_style_bg_color(bar, lv_color_hex(tk->track), LV_PART_MAIN);
        lv_obj_set_style_radius(bar, 4, LV_PART_MAIN);
        lv_obj_set_style_radius(bar, 4, LV_PART_INDICATOR);
        ui_bind_bar(bar, UI_BC_METER_RMS, i);
        ui_bind_indicator(bar, UI_BC_METER_LEVEL, i, tk->level);
        ui_label(row, tk->font_l, tk->dim, LV_SYMBOL_RIGHT);
        ui_connect_index(row, UI_ACT_ROUTE_PICK, i);
    }
    lv_obj_t *foot = ui_box(box, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(foot, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(foot, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(foot, 16, 0);
    lv_obj_t *note = wrap_text(foot, tk->font_m, tk->dim, TR(COMMON_ROUTER_NOTE));
    lv_obj_set_width(note, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(note, 1);
    lv_obj_t *reset = camera_big_button(foot, TR(COMMON_PROFILE_ROUTES), tk->primary, 300, 64); /* back to the profile's */
    ui_bind_visible(reset, UI_ROUTE_RESET_SHOWN, 0);
    ui_connect_index(reset, UI_ACT_ROUTE_PICK, UI_NB);
    lv_obj_t *lock = wrap_text(box, tk->font_m, tk->level_text[UI_LEVEL_WARN], "");
    lv_subject_add_observer_obj(ui_subject(UI_SHOW_MODE, 0), route_lock_note, lock, NULL);
    lv_subject_add_observer_obj(ui_subject(UI_ROUTE_CHANGE, 0), route_lock_note, lock, NULL);
    ui_route_host(box, &style);
}

/* ------------------------------------------------------------------------- */

const camera_page_t camera_pages[CAMERA_PAGES] = {
    {0, "live-1", UI_PAGE_STATUS, UI_T_CAM_PAGE_ALL, live_all},
    {0, "live-2", UI_PAGE_STATUS, UI_T_CAM_PAGE_DETAILS, live_details},
    /* CAMERA_PHONE_PAGE..: only as many as the plan's phone-only streams fill (UI_PS_PAGES) */
    {0, CAMERA_PHONE_PAGE, UI_PAGE_STATUS, UI_T_CAM_PAGE_PHONES, live_phones},
    {0, "live-4", UI_PAGE_STATUS, UI_T_CAM_PAGE_PHONES_2, live_phones_2},
    {0, "live-5", UI_PAGE_STATUS, UI_T_CAM_PAGE_PHONES_3, live_phones_3},
    {1, "transmit-1", UI_PAGE_TX, UI_T_COMMON_TRANSMITTER_A, transmit_1},
    {1, "transmit-2", UI_PAGE_TX, UI_T_COMMON_TRANSMITTER_B, transmit_2},
    {1, "transmit-3", UI_PAGE_TX, UI_T_COMMON_WIFI, transmit_wifi},
    {2, "checks-1", UI_PAGE_TOOLS, UI_T_CAM_PAGE_ROUTING, checks_routing},
    {2, "checks-2", UI_PAGE_TOOLS, UI_T_CAM_PAGE_LISTEN, checks_listen},
    {3, "setup-1", UI_PAGE_TOOLS, UI_T_CAM_PAGE_SHOWMODE, setup_show},
    {3, "setup-2", UI_PAGE_TOOLS, UI_T_CAM_PAGE_PROFILE, setup_profile},
    {3, "setup-3", UI_PAGE_TOOLS, UI_T_CAM_PAGE_DISPLAY, setup_display},
    {3, "setup-4", UI_PAGE_TOOLS, UI_T_CAM_PAGE_ROUTER, setup_router},
};
