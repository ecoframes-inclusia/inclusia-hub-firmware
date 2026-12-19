/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "inclusia": the frame, the tabs and the theme's timers (inclusia.h).
 */
#include "inclusia.h"

#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "ui_actions.h"
#include "ui_confirm.h"
#include "ui_fonts.h"
#include "ui_ov.h"
#include "ui_perf.h"
#include "ui_route.h"
#include "ui_screens.h"
#include "ui_theme.h"

#define PAGES         (INC_TAB_SETUP + INC_SETUP_SECTIONS)
#define TAB_PAD       14  /* either side of a tab's word: the line above it is this much wider */
#define TAB_GAP       8
#define BUTTON_H      44
#define SLOW_MS       1000
/* R8: the levels' timer runs every UI_OV_METER_MS (100 ms unless CONFIG_HUB_UI_METER_MS is lower). Only OVERVIEW's bars use
 * every tick; its numbers and lamps, AURACAST and FILM run every LEVELS_EVERY-th tick, so at 100 ms as before and their
 * text redraws do not multiply. */
#define LEVELS_EVERY  ((UI_OV_LEVELS_MS + UI_OV_METER_MS / 2) / UI_OV_METER_MS)
#define AIR_W         120

const ui_tokens_t inc_tk = {
    .bg = INC_BG,
    .panel = INC_PANEL,
    .text = INC_TEXT,
    .dim = INC_DIM,
    .on_fill = INC_TEXT,
    .track = INC_TRACK,
    .bar = INC_BG,
    .line = INC_LINE,
    .control = INC_RAISED,
    .level = {INC_FAINT, INC_OK, INC_WARN, INC_ERR},
    .level_text = {INC_DIM, INC_OK, INC_WARN, INC_ERR},
    .primary = INC_ACCENT,
    .secondary = INC_ACCENT,
    .dark = true,
    .font_xl = &ui_font_inc_xl,
    .font_l = &ui_font_inc_l,
    .font_m = &ui_font_inc_m,
    .radius = 3,
    .pad = 12,
    .gap = 8,
    .badge_radius = 3,
    .badge_pad_h = 10,
    .badge_pad_v = 3,
    .button_pad_h = 18,
    .button_pad_v = 10,
};

static const char *const s_ids[PAGES] = {"overview",     "auracast",     "phones",        "film",
                                         "system",       "setup-show",   "setup-checks",  "setup-router",
                                         "setup-profile", "setup-display", "setup-about"};
static const uint8_t s_roles[PAGES] = {UI_PAGE_STATUS, UI_PAGE_TX,    UI_PAGE_STATUS, UI_PAGE_STATUS, UI_PAGE_STATUS, UI_PAGE_TOOLS,
                                       UI_PAGE_TOOLS,  UI_PAGE_TOOLS, UI_PAGE_TOOLS,  UI_PAGE_TOOLS,  UI_PAGE_TOOLS};

static struct {
    lv_obj_t *page[INC_TABS], *tab[INC_TABS];
    lv_obj_t *tab_line, *page_name;
    lv_obj_t *air, *usb_dot, *usb, *phones_dot, *phones;
    lv_timer_t *levels_timer, *slow_timer;
    int now;
    int ticks; /* levels ticks since the last whole one (LEVELS_EVERY) */
} f;

/* ---- pieces ---- */

uint32_t inc_level_color(int level)
{
    return level == UI_LEVEL_OK      ? INC_OK
           : level == UI_LEVEL_WARN  ? INC_WARN
           : level == UI_LEVEL_ERROR ? INC_ERR
                                     : INC_FAINT;
}

void inc_text_color(lv_obj_t *o, uint32_t color)
{
    if (!lv_color_eq(lv_obj_get_style_text_color(o, LV_PART_MAIN), lv_color_hex(color))) {
        lv_obj_set_style_text_color(o, lv_color_hex(color), 0);
    }
}

void inc_bg_color(lv_obj_t *o, uint32_t color)
{
    if (!lv_color_eq(lv_obj_get_style_bg_color(o, LV_PART_MAIN), lv_color_hex(color))) {
        lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    }
}

void inc_border_color(lv_obj_t *o, uint32_t color)
{
    if (!lv_color_eq(lv_obj_get_style_border_color(o, LV_PART_MAIN), lv_color_hex(color))) {
        lv_obj_set_style_border_color(o, lv_color_hex(color), 0);
    }
}

void inc_font(lv_obj_t *o, const lv_font_t *font)
{
    if (lv_obj_get_style_text_font(o, LV_PART_MAIN) != font) {
        lv_obj_set_style_text_font(o, font, 0);
    }
}

void inc_hidden(lv_obj_t *o, bool hidden)
{
    if (lv_obj_is_hidden(o) != hidden) {
        lv_obj_set_hidden(o, hidden);
    }
}

void inc_set_text(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
}

bool inc_line_fits(const char *s, const lv_font_t *font, int32_t w)
{
    lv_point_t p;
    lv_text_get_size(&p, s, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return p.x <= w;
}

static bool in_clip(lv_layer_t *layer, const lv_area_t *a)
{
    const lv_area_t *c = &layer->_clip_area;
    return a->x1 <= c->x2 && a->x2 >= c->x1 && a->y1 <= c->y2 && a->y2 >= c->y1;
}

void inc_fill(lv_layer_t *layer, uint32_t color, int32_t x1, int32_t y1, int32_t x2, int32_t y2)
{
    lv_area_t r = {x1, y1, x2, y2};
    if (in_clip(layer, &r)) {
        lv_draw_fill_dsc_t dsc;
        lv_draw_fill_dsc_init(&dsc);
        dsc.color = lv_color_hex(color);
        lv_draw_fill(layer, &dsc, &r);
    }
}

void inc_text(lv_layer_t *layer, const char *s, const lv_font_t *font, uint32_t color, int32_t x1, int32_t y1, int32_t x2,
              int32_t y2, lv_text_align_t align, int32_t letter_space)
{
    lv_area_t a = {x1, y1, x2, y2};
    if (!s[0] || !in_clip(layer, &a)) {
        return;
    }
    lv_draw_label_dsc_t t;
    lv_draw_label_dsc_init(&t);
    t.text = s;
    t.font = font;
    t.color = lv_color_hex(color);
    t.align = align;
    t.letter_space = letter_space;
    t.text_static = 1;
    lv_draw_label(layer, &t, &a);
}

lv_obj_t *inc_chip(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h)
{
    lv_obj_t *l = inc_label(parent, &ui_font_inc_xs, INC_DIM, x, y, w, h, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_style_text_letter_space(l, 1, 0);
    lv_obj_set_style_pad_top(l, (h - lv_font_get_line_height(&ui_font_inc_xs)) / 2 - 1, 0);
    lv_obj_set_style_border_width(l, 1, 0);
    lv_obj_set_style_border_color(l, lv_color_hex(INC_DIM), 0);
    lv_obj_set_style_radius(l, 3, 0);
    return l;
}

lv_obj_t *inc_pill(lv_obj_t *parent, int32_t x, int32_t y)
{
    return inc_chip(parent, x, y, 90, 26);
}

void inc_pill_set(lv_obj_t *pill, const char *text, uint32_t color)
{
    lv_point_t p;
    lv_text_get_size(&p, text, &ui_font_inc_xs, 1, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_obj_set_width(pill, p.x + 22);
    inc_set_text(pill, text);
    inc_text_color(pill, color);
    inc_border_color(pill, color);
}

void inc_name_and_sub(lv_obj_t *name_label, lv_obj_t *sub_label, const char *name, const char *sub, int32_t w)
{
    static const lv_font_t *const fonts[3] = {&ui_font_inc_l, &ui_font_inc_m, &ui_font_inc_s};
    const lv_font_t *font = NULL;
    for (int i = 0; i < 3 && font == NULL; i++) {
        font = inc_line_fits(name, fonts[i], w) ? fonts[i] : NULL;
    }
    inc_font(name_label, font ? font : &ui_font_inc_s);
    lv_obj_set_height(name_label, font ? 22 : 40);
    inc_set_text(name_label, name);
    const lv_font_t *small = inc_line_fits(sub, &ui_font_inc_s, w) ? &ui_font_inc_s : &ui_font_inc_xs;
    const bool shown = font && inc_line_fits(sub, small, w);
    inc_font(sub_label, small);
    inc_set_text(sub_label, shown ? sub : "");
}

lv_obj_t *inc_wrap(lv_obj_t *parent, const lv_font_t *font, uint32_t color, int32_t x, int32_t y, int32_t w, int32_t h)
{
    lv_obj_t *l = inc_label(parent, font, color, x, y, w, h, LV_TEXT_ALIGN_LEFT);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    return l;
}

lv_obj_t *inc_caps(lv_obj_t *parent, const char *text, int32_t x, int32_t y, int32_t w)
{
    lv_obj_t *l = inc_label(parent, &ui_font_inc_xs, INC_DIM, x, y, w, 17, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_style_text_letter_space(l, 1, 0);
    lv_label_set_text(l, text);
    return l;
}

static lv_obj_t *hit_on(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, lv_event_code_t code, lv_event_cb_t cb,
                        void *user)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_clickable(o, true);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_add_event_cb(o, cb, code, user);
    return o;
}

lv_obj_t *inc_hit(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, lv_event_cb_t cb, void *user)
{
    return hit_on(parent, x, y, w, h, LV_EVENT_CLICKED, cb, user);
}

lv_obj_t *inc_hit_press(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, lv_event_cb_t cb, void *user)
{
    return hit_on(parent, x, y, w, h, LV_EVENT_PRESSED, cb, user);
}

void inc_press_answered(void)
{
    lv_indev_t *indev = lv_indev_active();
    if (indev) {
        lv_indev_wait_release(indev);
    }
}

void inc_segments(lv_obj_t *m, int32_t h)
{
    lv_obj_remove_style_all(m);
    lv_obj_set_scrollable(m, false);
    lv_obj_set_size(m, lv_pct(100), h);
    lv_obj_set_style_pad_gap(m, 6, 0);
    lv_obj_set_style_radius(m, 3, LV_PART_ITEMS);
    lv_obj_set_style_border_width(m, 1, LV_PART_ITEMS);
    lv_obj_set_style_border_color(m, lv_color_hex(INC_FAINT), LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(m, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(m, lv_color_hex(INC_BG), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(m, lv_color_hex(INC_RAISED), (uint32_t)LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(m, lv_color_hex(INC_RAISED), (uint32_t)LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_border_color(m, lv_color_hex(INC_ACCENT), (uint32_t)LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(m, lv_color_hex(INC_TEXT), LV_PART_ITEMS);
    lv_obj_set_style_text_color(m, lv_color_hex(INC_ACCENT), (uint32_t)LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(m, lv_color_hex(INC_FAINT), (uint32_t)LV_PART_ITEMS | LV_STATE_DISABLED);
    lv_obj_set_style_border_color(m, lv_color_hex(INC_LINE), (uint32_t)LV_PART_ITEMS | LV_STATE_DISABLED);
    lv_obj_set_style_text_font(m, &ui_font_inc_s, LV_PART_ITEMS);
}

lv_obj_t *inc_slider(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t min)
{
    lv_obj_t *s = lv_slider_create(parent);
    lv_slider_set_range(s, min, 100);
    lv_obj_set_pos(s, x, y);
    lv_obj_set_size(s, w, 4);
    lv_obj_set_style_radius(s, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(s, 0, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s, lv_color_hex(INC_TRACK), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s, lv_color_hex(INC_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_bg_color(s, lv_color_hex(INC_TEXT), LV_PART_KNOB);
    lv_obj_set_style_pad_all(s, 11, LV_PART_KNOB);
    lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_ext_click_area(s, 24);
    return s;
}

lv_obj_t *inc_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, int32_t x, int32_t y, int32_t w, int32_t h,
                    lv_text_align_t align)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w, h);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(l, align, 0);
    lv_label_set_text_static(l, "");
    return l;
}

lv_obj_t *inc_rule(lv_obj_t *parent, uint32_t color, int32_t x, int32_t y, int32_t w, int32_t h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_clickable(o, false);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    return o;
}

lv_obj_t *inc_button(lv_obj_t *parent, const char *text, uint32_t color, int32_t w, int32_t h)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_scrollable(b, false);
    lv_obj_set_clickable(b, true);
    lv_obj_set_size(b, w, h);
    lv_obj_set_style_radius(b, 3, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_border_color(b, lv_color_hex(INC_LINE), LV_STATE_DISABLED);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0); /* opaque: a press is a colour swap (R6) */
    lv_obj_set_style_bg_color(b, lv_color_hex(INC_BG), 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(INC_RAISED), LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(b, lv_color_hex(INC_RAISED), LV_STATE_CHECKED);
    lv_obj_set_style_border_color(b, lv_color_hex(INC_ACCENT), LV_STATE_CHECKED);
    lv_obj_set_style_text_color(b, lv_color_hex(INC_ACCENT), LV_STATE_CHECKED);
    lv_obj_set_style_text_font(b, &ui_font_inc_s, 0);
    lv_obj_set_style_text_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_text_color(b, lv_color_hex(INC_FAINT), LV_STATE_DISABLED);
    lv_obj_set_style_text_letter_space(b, 1, 0);
    lv_obj_set_style_text_align(b, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP); /* a long name takes two lines (R13) */
    lv_obj_set_width(l, w - 10);
    lv_label_set_text(l, text);
    lv_obj_center(l);
    return b;
}

/* ---- pages and tabs ---- */

static void show_tab_line(int page)
{
    lv_obj_t *t = f.tab[page];
    lv_obj_update_layout(t);
    lv_obj_set_pos(f.tab_line, lv_obj_get_x(t), INC_H - INC_BOTTOM_H);
    lv_obj_set_width(f.tab_line, lv_obj_get_width(t));
}

static void page_fresh(int tab);

static void go_page(int page)
{
    if (page < 0 || page >= INC_TABS || page == f.now) {
        return;
    }
    page_fresh(page);
    lv_obj_set_hidden(f.page[f.now], true);
    lv_obj_set_hidden(f.page[page], false);
    f.now = page;
}

static void set_tab(int page)
{
    for (int i = 0; i < INC_TABS; i++) {
        inc_text_color(f.tab[i], i == page ? INC_TEXT : INC_DIM);
    }
    show_tab_line(page);
    inc_set_text(f.page_name, lv_label_get_text(f.tab[page]));
}

/* The finger gets its answer first (R4): the tab line and the page name in their own refresh, then the page. */
/* On the finger's press, not its release: it stays down 94-578 ms (bench 2026-11-02), a wait on top of the page's. A swipe
 * that starts on a tab ends there: that tab is the answer. */
static void tab_pressed(lv_event_t *e)
{
    const int page = (int)(intptr_t)lv_event_get_user_data(e);
    inc_press_answered();
    if (page == f.now) {
        return;
    }
    set_tab(page);
    lv_refr_now(lv_obj_get_display(f.tab[page]));
    ui_perf_tap_acted();
    go_page(page);
}

/* A swipe jumps to the next or the previous tab (R2), except on a slider, whose finger moves its knob. */
static void gesture(lv_event_t *e)
{
    (void)e;
    lv_indev_t *indev = lv_indev_active();
    if (indev == NULL || lv_obj_check_type(lv_indev_get_active_obj(), &lv_slider_class)) {
        return;
    }
    const lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    const int to = dir == LV_DIR_LEFT ? f.now + 1 : dir == LV_DIR_RIGHT ? f.now - 1 : -1;
    if (to >= 0 && to < INC_TABS) {
        lv_indev_wait_release(indev);
        set_tab(to);
        lv_refr_now(lv_obj_get_display(f.tab[to]));
        go_page(to);
    }
}

static const ui_text_t k_tab_names[INC_TABS] = {UI_T_OV_TAB_OVERVIEW, UI_T_OV_TAB_AURACAST, UI_T_OV_TAB_PHONES,
                                                UI_T_OV_TAB_FILM,     UI_T_OV_TAB_SYSTEM,   UI_T_OV_TAB_SETUP};

/* ---- the top bar ---- */

static void dot_observer(lv_observer_t *ob, lv_subject_t *subj)
{
    lv_obj_t *dot = lv_observer_get_target_obj(ob);
    lv_obj_set_style_bg_color(dot, lv_color_hex(inc_level_color((int)lv_subject_get_int(subj))), 0);
}

static lv_obj_t *dot_at(lv_obj_t *parent, int32_t x)
{
    lv_obj_t *d = inc_rule(parent, INC_FAINT, x, (INC_TOP_H - 8) / 2, 8, 8);
    lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
    return d;
}

static void badge_observer(lv_observer_t *ob, lv_subject_t *subj)
{
    lv_obj_set_hidden(lv_observer_get_target_obj(ob), lv_subject_get_int(subj) == 0);
}

static void build_top(lv_obj_t *scr)
{
    lv_obj_t *t = lv_obj_create(scr);
    lv_obj_remove_style_all(t);
    lv_obj_set_clickable(t, false);
    lv_obj_set_scrollable(t, false);
    lv_obj_set_pos(t, 0, 0);
    lv_obj_set_size(t, INC_W, INC_TOP_H);
    inc_rule(t, INC_LINE, 0, INC_TOP_H - 1, INC_W, 1);

    lv_obj_t *brand = inc_label(t, &ui_font_inc_s, INC_TEXT, INC_MARGIN, 15, 90, 18, LV_TEXT_ALIGN_LEFT);
    lv_label_set_text_static(brand, "INCLUSIA");
    lv_obj_set_style_text_letter_space(brand, 2, 0);
    f.page_name = inc_label(t, &ui_font_inc_s, INC_DIM, INC_MARGIN + 90, 15, 200, 18, LV_TEXT_ALIGN_LEFT);
    lv_obj_set_style_text_letter_space(f.page_name, 2, 0);

    /* From the right: fixed boxes, so a changing value moves nothing (R8). */
    lv_obj_t *up = inc_label(t, &ui_font_inc_m, INC_DIM, INC_W - INC_MARGIN - 96, 14, 96, 20, LV_TEXT_ALIGN_RIGHT);
    ui_bind_text(up, UI_UPTIME_TEXT, 0, NULL);
    inc_rule(t, INC_LINE, INC_W - INC_MARGIN - 112, 14, 1, 20);

    f.phones = inc_label(t, &ui_font_inc_l, INC_TEXT, INC_W - INC_MARGIN - 112 - 110, 13, 96, 22, LV_TEXT_ALIGN_LEFT);
    f.phones_dot = dot_at(t, INC_W - INC_MARGIN - 112 - 126);
    inc_rule(t, INC_LINE, INC_W - INC_MARGIN - 112 - 140, 14, 1, 20);

    f.usb = inc_label(t, &ui_font_inc_l, INC_TEXT, INC_W - INC_MARGIN - 252 - 110, 13, 96, 22, LV_TEXT_ALIGN_LEFT);
    f.usb_dot = dot_at(t, INC_W - INC_MARGIN - 252 - 126);
    inc_rule(t, INC_LINE, INC_W - INC_MARGIN - 252 - 140, 14, 1, 20);

    /* Wider than the others: the Greek "ON AIR 4/4" is the longest of them. */
    f.air = inc_label(t, &ui_font_inc_l, INC_TEXT, INC_W - INC_MARGIN - 392 - 14 - AIR_W, 13, AIR_W, 22, LV_TEXT_ALIGN_LEFT);
    lv_obj_t *air_dot = dot_at(t, INC_W - INC_MARGIN - 392 - 30 - AIR_W);
    lv_subject_add_observer_obj(ui_subject(UI_AIR_LEVEL, 0), dot_observer, air_dot, NULL);
    inc_rule(t, INC_LINE, INC_W - INC_MARGIN - 392 - 44 - AIR_W, 14, 1, 20);

    /* SHOW MODE: red outline, only while show mode is on. */
    lv_point_t p;
    lv_text_get_size(&p, TR(OV_SHOW_MODE), &ui_font_inc_xs, 2, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    const int32_t bw = p.x + 24;
    lv_obj_t *badge = lv_label_create(t);
    lv_label_set_text(badge, TR(OV_SHOW_MODE));
    lv_obj_set_pos(badge, INC_W - INC_MARGIN - 392 - 60 - AIR_W - bw, 11);
    lv_obj_set_size(badge, bw, 26);
    lv_obj_set_style_text_font(badge, &ui_font_inc_xs, 0);
    lv_obj_set_style_text_color(badge, lv_color_hex(INC_ERR), 0);
    lv_obj_set_style_text_letter_space(badge, 2, 0);
    lv_obj_set_style_text_align(badge, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_top(badge, 5, 0);
    lv_obj_set_style_border_width(badge, 1, 0);
    lv_obj_set_style_border_color(badge, lv_color_hex(INC_ERR), 0);
    lv_obj_set_style_radius(badge, 3, 0);
    lv_subject_add_observer_obj(ui_subject(UI_SHOW_MODE, 0), badge_observer, badge, NULL);
}

/* ---- the bottom bar ---- */

static void build_bottom(lv_obj_t *scr)
{
    lv_obj_t *b = lv_obj_create(scr);
    lv_obj_remove_style_all(b);
    lv_obj_set_clickable(b, false);
    lv_obj_set_scrollable(b, false);
    lv_obj_set_pos(b, 0, INC_H - INC_BOTTOM_H);
    lv_obj_set_size(b, INC_W, INC_BOTTOM_H);
    inc_rule(b, INC_LINE, 0, 0, INC_W, 1);

    int32_t x = INC_MARGIN;
    for (int i = 0; i < INC_TABS; i++) {
        lv_point_t p;
        const char *name = ui_text(k_tab_names[i]);
        lv_text_get_size(&p, name, &ui_font_inc_m, 2, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        lv_obj_t *t = lv_label_create(b);
        lv_label_set_text(t, name);
        lv_obj_set_pos(t, x, 0);
        lv_obj_set_size(t, p.x + 2 * TAB_PAD, INC_BOTTOM_H);
        lv_obj_set_style_pad_top(t, (INC_BOTTOM_H - lv_font_get_line_height(&ui_font_inc_m)) / 2, 0);
        lv_obj_set_style_text_font(t, &ui_font_inc_m, 0);
        lv_obj_set_style_text_letter_space(t, 2, 0);
        lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_clickable(t, true);
        lv_obj_add_event_cb(t, tab_pressed, LV_EVENT_PRESSED, (void *)(intptr_t)i);
        f.tab[i] = t;
        x += p.x + 2 * TAB_PAD + TAB_GAP;
    }

    lv_obj_t *stop = inc_button(b, TR(OV_STOP_HOLD), INC_ERR, 208, BUTTON_H);
    lv_obj_set_pos(stop, INC_W - INC_MARGIN - 208, (INC_BOTTOM_H - BUTTON_H) / 2);
    ui_connect(stop, UI_ACT_STOP);
    lv_obj_t *start = inc_button(b, TR(OV_START), INC_OK, 190, BUTTON_H);
    lv_obj_set_pos(start, INC_W - INC_MARGIN - 208 - 8 - 190, (INC_BOTTOM_H - BUTTON_H) / 2);
    ui_connect(start, UI_ACT_START);
}

/* ---- the theme's timers: stopped while the screen is dark (R12) ---- */

static int64_t uptime_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void levels_tick(lv_timer_t *timer)
{
    (void)timer;
    if (ui_screens_refresh_held()) {
        return;
    }
    const bool whole = ++f.ticks >= LEVELS_EVERY; /* always at 100 ms */
    if (whole) {
        f.ticks = 0;
    }
    switch (f.now) {
        case INC_TAB_OVERVIEW:
            ui_ov_tick_levels(uptime_ms());
            if (whole) {
                inc_levels_tick();
            } else {
                inc_levels_bars();
            }
            break;
        case INC_TAB_AURACAST:
            if (whole) {
                inc_auracast_tick();
            }
            break;
        case INC_TAB_FILM:
            if (whole) {
                inc_film_tick();
            }
            break;
        default:
            break;
    }
}

/* The page's data, read just before it shows too. */
static void page_fresh(int tab)
{
    switch (tab) {
        case INC_TAB_OVERVIEW:
            if (!ui_screens_refresh_held()) {
                ui_ov_tick_levels(uptime_ms());
            }
            inc_levels_sync();
            inc_overview_slow();
            break;
        case INC_TAB_AURACAST:
            inc_auracast_slow();
            break;
        case INC_TAB_PHONES:
            inc_phones_slow();
            break;
        case INC_TAB_FILM:
            inc_film_slow();
            break;
        case INC_TAB_SYSTEM:
            inc_system_slow();
            break;
        default:
            break;
    }
}

static void slow_refresh(void)
{
    const ui_ov_t *ov = ui_ov_get();
    if (!ui_screens_refresh_held()) {
        ui_ov_tick_slow(uptime_ms());
    }
    if (f.now == INC_TAB_OVERVIEW) {
        inc_levels_slow();
        inc_overview_slow();
    } else {
        page_fresh(f.now);
    }
    inc_details_slow();
    inc_set_text(f.air, ov->air_top);
    inc_set_text(f.usb, ov->usb);
    inc_set_text(f.phones, ov->phones_top);
    inc_bg_color(f.usb_dot, inc_level_color(ov->usb_level));
    inc_bg_color(f.phones_dot, inc_level_color(ov->phones_level));
}

static void slow_tick(lv_timer_t *timer)
{
    (void)timer;
    slow_refresh();
}

static void set_dark(bool dark)
{
    lv_timer_t *timers[] = {f.levels_timer, f.slow_timer};
    for (size_t i = 0; i < sizeof timers / sizeof timers[0]; i++) {
        if (timers[i] && dark) {
            lv_timer_pause(timers[i]);
        } else if (timers[i]) {
            lv_timer_resume(timers[i]);
        }
    }
    if (!dark && f.slow_timer) {
        slow_refresh(); /* one fresh read: the frame drawn before the light is right (R5) */
        page_fresh(f.now);
    }
}

static void screen_deleted(lv_event_t *e)
{
    (void)e;
    if (f.levels_timer) {
        lv_timer_delete(f.levels_timer);
    }
    if (f.slow_timer) {
        lv_timer_delete(f.slow_timer);
    }
    memset(&f, 0, sizeof f);
}

static void build(lv_display_t *disp, lv_obj_t *scr)
{
    memset(&f, 0, sizeof f);
    ui_kit_begin(disp, scr, &inc_tk);
    lv_obj_set_style_bg_color(scr, lv_color_hex(INC_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);
    ui_scrollbar_off(scr);
    lv_obj_set_scrollable(scr, false);
    lv_obj_add_event_cb(scr, screen_deleted, LV_EVENT_DELETE, NULL);
    lv_obj_add_event_cb(scr, gesture, LV_EVENT_GESTURE, NULL);

    if (!ui_screens_refresh_held()) {
        ui_ov_tick_levels(uptime_ms());
        ui_ov_tick_slow(uptime_ms());
    }
    ui_route_set_page(INC_TAB_SETUP + INC_SETUP_ROUTER);

    build_top(scr);

    /* Pages built once, only shown or hidden from here on (R3). */
    static void (*const builds[INC_TABS])(lv_obj_t *, const ui_tokens_t *) = {inc_overview_build, inc_auracast_build,
                                                                              inc_phones_build,   inc_film_build,
                                                                              inc_system_build,   inc_setup_build};
    static const char *const tab_ids[INC_TABS] = {"overview", "auracast", "phones", "film", "system", "setup"};
    for (int i = 0; i < INC_TABS; i++) {
        lv_obj_t *p = f.page[i] = lv_obj_create(scr);
        lv_obj_remove_style_all(p);
        lv_obj_set_clickable(p, false);
        lv_obj_set_scrollable(p, false);
        lv_obj_set_pos(p, 0, INC_TOP_H);
        lv_obj_set_size(p, INC_W, INC_PAGE_H);
        ui_perf_build_page(tab_ids[i], builds[i], p, &inc_tk);
        lv_obj_set_hidden(p, i != 0);
    }

    build_bottom(scr);
    f.tab_line = inc_rule(scr, INC_ACCENT, 0, INC_H - INC_BOTTOM_H, 10, 2);
    set_tab(0);

    inc_details_build(scr);
    slow_refresh();
    for (int i = 0; i < INC_TABS; i++) { /* every page right before its first showing, not only after it */
        page_fresh(i);
    }
    f.levels_timer = lv_timer_create(levels_tick, UI_OV_METER_MS, NULL);
    f.slow_timer = lv_timer_create(slow_tick, SLOW_MS, NULL);

    ui_confirm_host(scr, inc_button, INC_DIM, INC_WARN); /* over every page, last */
}

void inc_show_page(int page)
{
    const int tab = page >= INC_TAB_SETUP ? INC_TAB_SETUP : page;
    if (page >= INC_TAB_SETUP) {
        inc_setup_section(page - INC_TAB_SETUP);
    }
    set_tab(tab);
    go_page(tab);
}

int inc_tab_now(void)
{
    return f.now;
}

static int page_now(void)
{
    return f.now == INC_TAB_SETUP ? INC_TAB_SETUP + inc_setup_section_now() : f.now;
}

const ui_theme_t ui_theme_inclusia = {
    .id = "inclusia",
    .label = UI_T_THEME_INCLUSIA,
    .build = build,
    .pages = PAGES,
    .page_ids = s_ids,
    .page_roles = s_roles,
    .show_page = inc_show_page,
    .page_now = page_now,
    .set_dark = set_dark,
};
