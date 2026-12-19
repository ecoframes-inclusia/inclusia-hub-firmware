/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "hifi-blue": the pages after SHOW (hifi_show.c). Thin lines between rows, upper-case
 * labels with letter spacing, Manrope Light values, outlined buttons. Every control is wired with
 * ui_connect(), so the show-mode locks and the 2 s holds are those of ui_actions.c.
 */
#include "hifi.h"

#include "ui_route.h"
#include "ui_theme.h"

void hifi_show_page(lv_obj_t *page, const ui_tokens_t *tk);  /* hifi_show.c */
void hifi_phone_page(lv_obj_t *page, const ui_tokens_t *tk); /* hifi_show.c: PHONE ONLY, its streams 1-4 */
void hifi_phone_page_2(lv_obj_t *page, const ui_tokens_t *tk); /* ... 5-8 */
void hifi_phone_page_3(lv_obj_t *page, const ui_tokens_t *tk); /* ... 9-12 */

static void column(lv_obj_t *page, int32_t gap)
{
    lv_obj_set_flex_flow(page, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_gap(page, gap, 0);
}

static lv_obj_t *text_block(lv_obj_t *page, const lv_font_t *font, uint32_t color, const char *text)
{
    lv_obj_t *l = ui_label(page, font, color, text);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    return l;
}

static lv_obj_t *cell(lv_obj_t *row, int32_t pct, const lv_font_t *font, uint32_t color, const char *text)
{
    lv_obj_t *l = ui_label(row, font, color, text);
    lv_obj_set_width(l, lv_pct(pct));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    return l;
}

/* A label / value row with a slider for action `a` (min..100) and its percentage (field `f`). */
static void slider_row(lv_obj_t *parent, const char *label, int32_t min, ui_action_t a, ui_field_t f)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *r = hifi_row(parent, label);
    lv_obj_set_style_pad_ver(r, 22, 0);
    lv_obj_set_style_pad_gap(r, 32, 0);
    lv_obj_t *s = lv_slider_create(r);
    lv_slider_set_range(s, min, 100);
    lv_obj_set_size(s, lv_pct(50), 4);
    lv_obj_set_style_bg_color(s, lv_color_hex(tk->line), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s, lv_color_hex(tk->primary), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s, lv_color_hex(tk->text), LV_PART_KNOB);
    lv_obj_set_style_pad_all(s, 12, LV_PART_KNOB); /* a knob big enough for a finger */
    lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_ext_click_area(s, 24);
    ui_connect(s, a);
    lv_label_bind_text(ui_label(r, tk->font_l, tk->text, "-"), ui_subject(f, 0), "%d %%");
}

/* ------------------------------------------------------------------------- */
/* BROADCASTS                                                                 */
/* ------------------------------------------------------------------------- */

static void broadcasts(lv_obj_t *page, const ui_tokens_t *tk)
{
    static uint32_t changed[UI_LEVELS]; /* by UI_BC_ROUTE_CHANGED: 0 text, 1 amber */
    changed[0] = tk->text;
    changed[1] = changed[2] = changed[3] = tk->level_text[UI_LEVEL_WARN];
    static const int32_t w[5] = {34, 12, 14, 14, 26};
    static const ui_text_t heads[5] = {UI_T_HIFI_COL_BROADCAST, UI_T_HIFI_COL_LANGUAGE, UI_T_HIFI_COL_MODULE,
                                       UI_T_HIFI_COL_LAPTOP, UI_T_HIFI_COL_STATE};
    column(page, 0);
    lv_obj_t *head = ui_box(page, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_bottom(head, 10, 0);
    lv_obj_set_style_border_side(head, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(head, 1, 0);
    lv_obj_set_style_border_color(head, lv_color_hex(tk->line), 0);
    for (int k = 0; k < 5; k++) {
        lv_obj_t *l = hifi_caps(head, ui_text(heads[k]));
        lv_obj_set_width(l, lv_pct(w[k]));
    }
    for (int i = 0; i < UI_NB; i++) {
        lv_obj_t *r = ui_box(page, LV_FLEX_FLOW_ROW, false);
        lv_obj_set_width(r, lv_pct(100));
        lv_obj_set_flex_grow(r, 1);
        lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, lv_color_hex(tk->line), 0);
        ui_bind_visible(r, UI_BC_ENABLED, i); /* only what is on air (ADR-0025 point 6) */
        lv_obj_t *who = ui_box(r, LV_FLEX_FLOW_COLUMN, false);
        lv_obj_set_size(who, lv_pct(w[0]), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_gap(who, 2, 0);
        lv_obj_t *name = cell(who, 100, tk->font_l, tk->text, "-");
        lv_obj_set_height(name, lv_font_get_line_height(tk->font_l));
        ui_bind_text(name, UI_BC_NAME, i, TR(COMMON_UNUSED));
        lv_obj_t *prog = cell(who, 100, tk->font_m, tk->dim, "");
        lv_obj_set_height(prog, lv_font_get_line_height(tk->font_m));
        ui_bind_text(prog, UI_BC_PROGRAM, i, NULL);
        ui_bind_text(cell(r, w[1], tk->font_l, tk->text, "-"), UI_BC_LANG, i, "-");
        ui_bind_text(cell(r, w[2], tk->font_l, tk->text, "-"), UI_BC_BOARD_TEXT, i, "-");
        lv_obj_t *src = cell(r, w[3], tk->font_l, tk->text, "-");
        ui_bind_text(src, UI_BC_ROUTE, i, "-"); /* live route; amber when it is not the profile's */
        ui_bind_text_color(src, UI_BC_ROUTE_CHANGED, i, changed);
        hifi_pill(r, UI_BC_BADGE, UI_BC_BADGE_LEVEL, i);
    }
    /* The laptop's USB audio: the top bar has its state, this row adds the buffer and underruns. */
    lv_obj_t *usb = ui_box(page, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(usb, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(usb, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(usb, 12, 0);
    lv_obj_set_width(hifi_caps(usb, TR(HIFI_LAPTOP_USB)), lv_pct(w[0]));
    int32_t row_w = lv_display_get_horizontal_resolution(lv_obj_get_display(page)) - 2 * HIFI_PAD_X;
    lv_obj_t *state = hifi_status(usb, UI_USB_SHORT, UI_USB_LEVEL, 0, false);
    /* the detail under STATE; under LAPTOP in the usbauto build, whose detail also names the port */
    bool wide = ui_get_int(UI_USB_AUTO, 0);
    int32_t span = w[1] + w[2] + (wide ? 0 : w[3]);
    lv_obj_set_width(state, row_w * span / 100 + (wide ? 1 : 2) * tk->gap);
    ui_bind_text(ui_label(usb, tk->font_m, tk->dim, ""), UI_USB_DETAIL, 0, NULL);
}

/* ------------------------------------------------------------------------- */
/* TRANSMITTER A, TRANSMITTER B (the S31 boards), WI-FI                       */
/* ------------------------------------------------------------------------- */

static void transmitter(lv_obj_t *page, int link)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    column(page, 0);
    lv_obj_t *t = hifi_title(page, link ? TR(COMMON_TRANSMITTER_B) : TR(COMMON_TRANSMITTER_A), TR(HIFI_TX_SUB));
    hifi_pill(t, UI_TX_BADGE, UI_TX_LEVEL, link);
    static const struct {
        ui_text_t label;
        ui_field_t field;
    } rows[] = {{UI_T_HIFI_TX_LINK, UI_TX_LINK},   {UI_T_HIFI_TX_FIRMWARE, UI_TX_FIRMWARE},
                {UI_T_HIFI_TX_BLUETOOTH, UI_TX_BT}, {UI_T_HIFI_TX_INPUT, UI_TX_INPUT},
                {UI_T_HIFI_TX_CLOCK, UI_TX_RATES},  {UI_T_HIFI_TX_CPU, UI_TX_CPU},
                {UI_T_HIFI_TX_SLOTS, UI_TX_SLOTS},  {UI_T_HIFI_TX_EVENT, UI_TX_EVENT}};
    for (size_t k = 0; k < sizeof rows / sizeof rows[0]; k++) {
        hifi_value(hifi_row(page, ui_text(rows[k].label)), tk->font_l, rows[k].field, link);
    }
}

static void s31_1(lv_obj_t *page, const ui_tokens_t *tk)
{
    transmitter(page, 0);
}

static void s31_2(lv_obj_t *page, const ui_tokens_t *tk)
{
    transmitter(page, 1);
}

static void wifi(lv_obj_t *page, const ui_tokens_t *tk)
{
    column(page, 0);
    lv_obj_t *t = hifi_title(page, TR(COMMON_WIFI), TR(HIFI_WIFI_SUB));
    hifi_pill(t, UI_MCAST_STATE, UI_MCAST_LEVEL, 0);
    lv_label_bind_text(ui_label(hifi_row(page, TR(HIFI_WIFI_DROPPED)), tk->font_l, tk->text, "-"),
                       ui_subject(UI_MCAST_DROPPED, 0), "%d");
    static uint32_t phones[UI_LEVELS], source[UI_LEVELS]; /* text, or amber (red) for a warning (an error) */
    phones[UI_LEVEL_NEUTRAL] = phones[UI_LEVEL_OK] = source[UI_LEVEL_NEUTRAL] = source[UI_LEVEL_OK] = tk->text;
    phones[UI_LEVEL_WARN] = phones[UI_LEVEL_ERROR] = source[UI_LEVEL_WARN] = tk->level_text[UI_LEVEL_WARN];
    source[UI_LEVEL_ERROR] = tk->level_text[UI_LEVEL_ERROR];
    for (int i = 0; i < UI_NB; i++) { /* the broadcasts' streams; none for an unused broadcast */
        lv_obj_t *r = hifi_row(page, "");
        lv_obj_t *n = lv_obj_get_child(r, 0); /* the label column shows the broadcast name */
        ui_bind_text(n, UI_BC_NAME, i, TR(COMMON_UNUSED));
        /* its source (the film audio plan), then pkt/s, errors and, with direct copies on, its phones */
        ui_bind_text_color(hifi_value(r, tk->font_l, UI_BC_MCAST, i), UI_BC_MCAST_LEVEL, i, source);
        ui_bind_visible(r, UI_BC_ENABLED, i);
    }
    /* The film audio plan (ADR-0025): its line and its warning (the profile's keys are on S1 SETUP). No row
     * without it. */
    if (ui_get_int(UI_PLAN_SHOWN, 0)) {
        lv_obj_t *r = hifi_row(page, TR(HIFI_WIFI_PLAN));
        lv_obj_t *col = ui_box(r, LV_FLEX_FLOW_COLUMN, false);
        lv_obj_set_height(col, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(col, 1);
        lv_obj_set_style_pad_gap(col, 2, 0);
        lv_obj_t *line = text_block(col, tk->font_m, tk->text, "-"); /* a sentence: the smaller font, one line */
        ui_bind_text(line, UI_PLAN_TEXT, 0, "-");
        ui_bind_text_color(line, UI_PLAN_LEVEL, 0, source);
        lv_obj_t *note = text_block(col, tk->font_m, tk->level_text[UI_LEVEL_WARN], "");
        ui_bind_text(note, UI_PLAN_NOTE, 0, NULL);
        static uint32_t alarm[UI_LEVELS]; /* a warning, red with the hub's overload */
        alarm[UI_LEVEL_NEUTRAL] = alarm[UI_LEVEL_OK] = alarm[UI_LEVEL_WARN] = tk->level_text[UI_LEVEL_WARN];
        alarm[UI_LEVEL_ERROR] = tk->level_text[UI_LEVEL_ERROR];
        ui_bind_text_color(note, UI_PLAN_LEVEL, 0, alarm);
        ui_bind_visible(note, UI_PLAN_NOTE_SHOWN, 0);
    }
    /* The phone-only streams (ADR-0019) in one line, their own page being 09 PHONE ONLY; amber while one
     * waits. No row while the profile has none. */
    lv_obj_t *r = hifi_row(page, TR(HIFI_WIFI_PHONE_ONLY));
    ui_bind_text_color(hifi_value(r, tk->font_l, UI_PS_SUMMARY, 0), UI_PS_SUMMARY_LEVEL, 0, phones);
    ui_bind_visible(r, UI_PS_SHOWN, 0);
    /* Direct copies on (ADR-0014): all phones listening, of the hub's cap; amber while the hub is full
     * and refuses phones. No row while they are off. */
    r = hifi_row(page, TR(HIFI_WIFI_PHONES));
    ui_bind_text_color(hifi_value(r, tk->font_l, UI_DIRECT_TEXT, 0), UI_DIRECT_LEVEL, 0, phones);
    ui_bind_visible(r, UI_DIRECT_ON, 0);
    /* The setting behind it (control.ini [direct] or the build's), and refused values as a warning. */
    r = hifi_row(page, TR(HIFI_WIFI_COPIES));
    lv_obj_t *set = ui_box(r, LV_FLEX_FLOW_COLUMN, false);
    lv_obj_set_height(set, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(set, 1);
    lv_obj_set_style_pad_gap(set, 4, 0);
    ui_bind_text(text_block(set, tk->font_l, tk->text, "-"), UI_DIRECT_SETTING, 0, "-");
    lv_obj_t *note = text_block(set, tk->font_m, tk->level_text[UI_LEVEL_WARN], "");
    ui_bind_text(note, UI_DIRECT_SETTING_NOTE, 0, NULL);
    ui_bind_visible(note, UI_DIRECT_SETTING_NOTE_SHOWN, 0);
    ui_bind_visible(r, UI_DIRECT_SETTING_SHOWN, 0);
}

/* ------------------------------------------------------------------------- */
/* ROUTING TEST, LISTEN                                                       */
/* ------------------------------------------------------------------------- */

static void routing_label(lv_observer_t *o, lv_subject_t *s)
{
    lv_label_set_text(lv_observer_get_target_obj(o), lv_subject_get_int(s) ? TR(COMMON_ROUTING_ON) : TR(HIFI_ROUTING_START));
}

static void routing(lv_obj_t *page, const ui_tokens_t *tk)
{
    column(page, 28);
    text_block(page, tk->font_l, tk->text, TR(HIFI_ROUTING_TEXT));
    text_block(page, tk->font_m, tk->dim, TR(HIFI_ROUTING_NOTE));
    lv_obj_t *b = hifi_button(page, "", tk->level[UI_LEVEL_WARN], 560, 110);
    lv_obj_set_checkable(b, true);
    lv_obj_set_style_text_font(b, tk->font_l, 0);
    lv_obj_set_style_border_width(b, 3, LV_STATE_CHECKED);
    lv_subject_add_observer_obj(ui_subject(UI_ROUTING_TEST, 0), routing_label, lv_obj_get_child(b, 0), NULL);
    ui_connect(b, UI_ACT_ROUTING_TEST);
}

static void listening(lv_obj_t *page, const ui_tokens_t *tk)
{
    int n = (int)ui_get_int(UI_USB_CHANNELS, 0);
    bool eight = n == 8;
    bool bc = ui_action_available(UI_ACT_MONITOR_BC); /* the hub can play a broadcast as sent */
    column(page, 18);
    text_block(page, tk->font_l, tk->text, bc ? TR(COMMON_LISTEN_INTRO_BC) : TR(COMMON_LISTEN_INTRO));
    lv_obj_t *note = text_block(page, tk->font_m, tk->level_text[UI_LEVEL_WARN], ""); /* e.g. no speaker */
    ui_bind_text(note, UI_MONITOR_NOTE, 0, NULL);
    ui_bind_visible(note, UI_MONITOR_NOTE_SHOWN, 0);
    lv_obj_t *m = lv_buttonmatrix_create(page);
    lv_buttonmatrix_set_map(m, ui_listen_map(n));
    hifi_segments(m, n > 8 ? 2 * 72 + 14 : 96); /* 16 channels: two rows */
    if (eight) { /* two lines: "USB 3" over "L of 3+4" */
        lv_obj_set_style_text_font(m, tk->font_m, LV_PART_ITEMS);
        lv_obj_set_style_text_align(m, LV_TEXT_ALIGN_CENTER, LV_PART_ITEMS);
    }
    ui_connect(m, UI_ACT_MONITOR);
    lv_obj_t *list = ui_box(page, LV_FLEX_FLOW_COLUMN, false);
    lv_obj_set_size(list, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_gap(list, 0, 0);
    for (int i = 0; i < UI_NB; i++) {
        lv_obj_t *r = hifi_row(list, "");
        ui_bind_text(lv_obj_get_child(r, 0), UI_BC_ROUTE, i, "-"); /* the channel(s) it plays now */
        hifi_value(r, tk->font_l, UI_BC_NAME, i);
        if (bc) { /* a tap: hear the broadcast as its listeners do */
            lv_obj_t *on = hifi_caps(r, TR(COMMON_LISTENING));
            lv_obj_set_style_text_color(on, lv_color_hex(tk->primary), 0);
            ui_bind_visible(on, UI_BC_LISTEN, i);
            lv_obj_set_style_bg_color(r, lv_color_hex(tk->primary), LV_STATE_PRESSED);
            lv_obj_set_style_bg_opa(r, LV_OPA_20, LV_STATE_PRESSED);
            lv_obj_set_clickable(r, true);
            ui_connect_index(r, UI_ACT_MONITOR_BC, i);
        }
    }
    if (ui_action_available(UI_ACT_MONITOR_VOLUME)) { /* also in show mode, like the brightness */
        slider_row(list, TR(HIFI_VOLUME), 0, UI_ACT_MONITOR_VOLUME, UI_MONITOR_VOLUME);
    }
}

/* ------------------------------------------------------------------------- */
/* SHOW MODE, SETUP                                                           */
/* ------------------------------------------------------------------------- */

static void mode_line(lv_observer_t *o, lv_subject_t *s)
{
    const ui_tokens_t *tk = ui_kit_tokens();
    lv_obj_t *l = lv_observer_get_target_obj(o);
    bool show = lv_subject_get_int(s) != 0;
    lv_label_set_text(l, show ? TR(HIFI_MODE_LINE_SHOW) : TR(HIFI_MODE_LINE_SETUP));
    lv_obj_set_style_text_color(l, lv_color_hex(tk->level_text[show ? UI_LEVEL_ERROR : UI_LEVEL_OK]), 0);
}

static void show_mode(lv_obj_t *page, const ui_tokens_t *tk)
{
    column(page, 26);
    lv_obj_t *state = ui_label(page, tk->font_xl, tk->text, "-");
    lv_subject_add_observer_obj(ui_subject(UI_SHOW_MODE, 0), mode_line, state, NULL);
    text_block(page, tk->font_l, tk->dim, TR(HIFI_SHOW_TEXT));
    lv_obj_t *r = ui_box(page, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_gap(r, 28, 0);
    ui_connect(hifi_button(r, TR(COMMON_ENTER_SHOW), tk->level[UI_LEVEL_WARN], 440, 104), UI_ACT_SHOW_ENTER);
    ui_connect(hifi_button(r, TR(COMMON_LEAVE_SHOW_HOLD), tk->dim, 440, 104), UI_ACT_SHOW_LEAVE);
}

static void setup(lv_obj_t *page, const ui_tokens_t *tk)
{
    column(page, 0);
    hifi_value(hifi_row(page, TR(HIFI_SETUP_PROFILE)), tk->font_xl, UI_PROFILE_NAME, 0);
    lv_obj_t *r = hifi_row(page, TR(HIFI_SETUP_DELAY));
    lv_label_bind_text(ui_label(r, tk->font_l, tk->text, "-"), ui_subject(UI_PROFILE_DELAY_MS, 0), "+%d ms");
    if (ui_get_int(UI_PLAN_SHOWN, 0)) { /* the profile's film-plan keys (ADR-0025), in the delay's row: no new row */
        lv_obj_t *set = ui_label(r, tk->font_m, tk->dim, "");
        lv_obj_set_flex_grow(set, 1);
        lv_obj_set_style_text_align(set, LV_TEXT_ALIGN_RIGHT, 0);
        lv_label_set_long_mode(set, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_height(set, lv_font_get_line_height(tk->font_m));
        ui_bind_text(set, UI_PLAN_SETTING, 0, NULL);
    }
    r = hifi_row(page, TR(HIFI_SETUP_MICROSD));
    lv_obj_set_style_pad_ver(r, 12, 0);
    lv_obj_set_style_pad_gap(r, 24, 0);
    ui_connect(hifi_button(r, TR(HIFI_SETUP_RELOAD), tk->primary, 320, HIFI_BUTTON_H), UI_ACT_RELOAD);
    lv_obj_t *col = ui_box(r, LV_FLEX_FLOW_COLUMN, false); /* the reload's result, and the card's state */
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_style_pad_gap(col, 4, 0);
    lv_obj_t *res = text_block(col, tk->font_l, tk->dim, "");
    ui_bind_text(res, UI_RELOAD_TEXT, 0, NULL);
    ui_bind_text_color(res, UI_RELOAD_LEVEL, 0, tk->level_text);
    lv_obj_t *sd = text_block(col, tk->font_m, tk->level_text[UI_LEVEL_WARN], ""); /* none, or read-only */
    ui_bind_text(sd, UI_CARD_NOTE, 0, NULL);
    ui_bind_visible(sd, UI_CARD_NOTE_SHOWN, 0);

    if (ui_get_int(UI_USB_AUTO, 0)) { /* the usbauto build: which card the laptop got (ADR-0011) */
        r = hifi_row(page, TR(HIFI_LAPTOP_USB));
        lv_obj_set_style_pad_ver(r, 12, 0);
        lv_obj_t *card = ui_box(r, LV_FLEX_FLOW_COLUMN, false);
        lv_obj_set_height(card, LV_SIZE_CONTENT);
        lv_obj_set_flex_grow(card, 1);
        lv_obj_set_style_pad_gap(card, 4, 0);
        ui_bind_text(text_block(card, tk->font_l, tk->text, "-"), UI_USB_CARD, 0, "-");
        lv_obj_t *hint = text_block(card, tk->font_m, tk->dim, "");
        ui_bind_text(hint, UI_USB_HINT, 0, NULL);
        ui_bind_visible(hint, UI_USB_HINT_SHOWN, 0);
    }

    slider_row(page, TR(HIFI_SETUP_BRIGHTNESS), 5, UI_ACT_BRIGHTNESS, UI_BRIGHTNESS);

    r = hifi_row(page, TR(HIFI_SETUP_THEME));
    lv_obj_set_style_pad_ver(r, 12, 0);
    lv_obj_t *t = ui_theme_buttons(r);
    hifi_segments(t, 72);
    lv_obj_set_flex_grow(t, 1);

    r = hifi_row(page, TR(HIFI_SETUP_ABOUT)); /* the product's full name (docs/ui.md "Names on the screen") */
    lv_obj_set_style_border_width(r, 0, 0);
    ui_label(r, tk->font_m, tk->text, UI_PRODUCT_NAME);
}

/* ------------------------------------------------------------------------- */
/* CHANNEL ROUTER (a setup page; router-mix, ADR-0009)                        */
/* ------------------------------------------------------------------------- */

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

static void router(lv_obj_t *page, const ui_tokens_t *tk)
{
    static const int32_t w[3] = {34, 36, 30};
    static const ui_text_t heads[3] = {UI_T_HIFI_COL_BROADCAST, UI_T_HIFI_COL_SOURCE, UI_T_HIFI_COL_OUTPUT};
    static ui_route_style_t style;
    static uint32_t meter[UI_LEVELS];
    style = (ui_route_style_t){hifi_button, hifi_segments, tk->dim, tk->primary, tk->level[UI_LEVEL_WARN]};
    meter[UI_LEVEL_NEUTRAL] = meter[UI_LEVEL_OK] = HIFI_CYAN;
    meter[UI_LEVEL_WARN] = tk->level[UI_LEVEL_WARN];
    meter[UI_LEVEL_ERROR] = tk->level[UI_LEVEL_ERROR];

    /* The box the picker covers; it goes with the page. */
    lv_obj_t *box = ui_box(page, LV_FLEX_FLOW_COLUMN, false);
    lv_obj_set_size(box, lv_pct(100), lv_pct(100));
    lv_obj_set_style_pad_gap(box, 0, 0);

    lv_obj_t *head = ui_box(box, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(head, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_bottom(head, 10, 0);
    lv_obj_set_style_border_side(head, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(head, 1, 0);
    lv_obj_set_style_border_color(head, lv_color_hex(tk->line), 0);
    for (int k = 0; k < 3; k++) {
        lv_obj_set_width(hifi_caps(head, ui_text(heads[k])), lv_pct(w[k]));
    }
    for (int i = 0; i < UI_NB; i++) {
        lv_obj_t *r = ui_box(box, LV_FLEX_FLOW_ROW, false);
        lv_obj_set_width(r, lv_pct(100));
        lv_obj_set_flex_grow(r, 1);
        lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, lv_color_hex(tk->line), 0);
        lv_obj_set_style_bg_color(r, lv_color_hex(tk->primary), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(r, LV_OPA_20, LV_STATE_PRESSED);
        lv_obj_set_clickable(r, true);

        lv_obj_t *who = ui_box(r, LV_FLEX_FLOW_COLUMN, false);
        lv_obj_set_size(who, lv_pct(w[0]), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_gap(who, 2, 0);
        lv_obj_t *name = cell(who, 100, tk->font_l, tk->text, "-");
        lv_obj_set_height(name, lv_font_get_line_height(tk->font_l));
        ui_bind_text(name, UI_BC_NAME, i, TR(COMMON_UNUSED));
        lv_obj_t *prog = cell(who, 100, tk->font_m, tk->dim, "");
        lv_obj_set_height(prog, lv_font_get_line_height(tk->font_m));
        ui_bind_text(prog, UI_BC_PROGRAM, i, NULL);
        lv_obj_t *src = ui_box(r, LV_FLEX_FLOW_COLUMN, false); /* the source, and a note under it */
        lv_obj_set_size(src, lv_pct(w[1]), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_gap(src, 2, 0);
        ui_bind_text(cell(src, 100, tk->font_l, tk->text, "-"), UI_BC_ROUTE_TEXT, i, "-");
        lv_obj_t *note = ui_label(src, tk->font_m, tk->level_text[UI_LEVEL_WARN], "");
        lv_obj_set_width(note, lv_pct(100));
        lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_max_height(note, 2 * lv_font_get_line_height(tk->font_m), 0);
        ui_bind_text(note, UI_BC_ROUTE_NOTE, i, NULL); /* a routing-check finding, or "changed · profile: USB 2" */
        ui_bind_visible(note, UI_BC_ROUTE_NOTE_SHOWN, i);

        /* what the broadcast carries now: a thin bar and the level */
        lv_obj_t *bar = lv_bar_create(r);
        lv_obj_set_height(bar, 6);
        lv_obj_set_flex_grow(bar, 1);
        lv_bar_set_range(bar, 0, UI_METER_MAX);
        lv_obj_set_style_radius(bar, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(bar, 0, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(bar, lv_color_hex(tk->track), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
        ui_bind_bar(bar, UI_BC_METER_RMS, i);
        ui_bind_indicator(bar, UI_BC_METER_LEVEL, i, meter);
        lv_obj_t *db = ui_label(r, tk->font_m, tk->dim, "--");
        lv_obj_set_width(db, 64);
        lv_obj_set_style_text_align(db, LV_TEXT_ALIGN_RIGHT, 0);
        ui_bind_text(db, UI_BC_RMS_DB, i, "--");
        ui_label(r, tk->font_l, tk->dim, LV_SYMBOL_RIGHT); /* tap for the picker */
        ui_connect_index(r, UI_ACT_ROUTE_PICK, i);
    }
    lv_obj_t *foot = ui_box(box, LV_FLEX_FLOW_ROW, false);
    lv_obj_set_size(foot, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_align(foot, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(foot, 12, 0);
    lv_obj_set_style_pad_gap(foot, 24, 0);
    lv_obj_t *note = text_block(foot, tk->font_m, tk->dim, TR(COMMON_ROUTER_NOTE));
    lv_obj_set_width(note, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(note, 1);
    lv_obj_t *reset = hifi_button(foot, TR(COMMON_PROFILE_ROUTES), tk->primary, 300, 56); /* back to the profile's */
    ui_bind_visible(reset, UI_ROUTE_RESET_SHOWN, 0);
    ui_connect_index(reset, UI_ACT_ROUTE_PICK, UI_NB);
    lv_obj_t *lock = text_block(box, tk->font_m, tk->level_text[UI_LEVEL_WARN], "");
    lv_subject_add_observer_obj(ui_subject(UI_SHOW_MODE, 0), route_lock_note, lock, NULL);
    lv_subject_add_observer_obj(ui_subject(UI_ROUTE_CHANGE, 0), route_lock_note, lock, NULL);
    ui_route_host(box, &style);
}

/* ------------------------------------------------------------------------- */

const hifi_page_t hifi_pages[HIFI_PAGES] = {
    {"show", UI_PAGE_STATUS, UI_T_HIFI_PAGE_SHOW, hifi_show_page},
    {"broadcasts", UI_PAGE_STATUS, UI_T_HIFI_PAGE_BROADCASTS, broadcasts},
    {"s31-1", UI_PAGE_TX, UI_T_HIFI_PAGE_TRANSMITTER_A, s31_1},
    {"s31-2", UI_PAGE_TX, UI_T_HIFI_PAGE_TRANSMITTER_B, s31_2},
    {"wifi", UI_PAGE_TX, UI_T_HIFI_PAGE_WIFI, wifi},
    {"routing", UI_PAGE_TOOLS, UI_T_HIFI_PAGE_ROUTING, routing},
    {"listen", UI_PAGE_TOOLS, UI_T_HIFI_PAGE_LISTEN, listening},
    {"showmode", UI_PAGE_TOOLS, UI_T_HIFI_PAGE_SHOWMODE, show_mode},
    /* HIFI_PHONE_PAGE..: only while the plan has that many phone-only streams (UI_PS_PAGES) */
    {"phones", UI_PAGE_STATUS, UI_T_HIFI_PAGE_PHONES, hifi_phone_page},
    {"phones-2", UI_PAGE_STATUS, UI_T_HIFI_PAGE_PHONES_2, hifi_phone_page_2},
    {"phones-3", UI_PAGE_STATUS, UI_T_HIFI_PAGE_PHONES_3, hifi_phone_page_3},
    /* the setup row (HIFI_SETUP_PAGES), opened with the SETUP button */
    {"setup", UI_PAGE_TOOLS, UI_T_HIFI_PAGE_SETUP, setup},
    {"router", UI_PAGE_TOOLS, UI_T_HIFI_PAGE_ROUTER, router},
};
