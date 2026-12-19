/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "inclusia": the hub's screen in the Inclusia family's look (plan look B: the Show Player's Cinema colours, Noto Sans,
 * 2 dB segment meters), with the fixed frame and the six pages of plan section 3. Flat and opaque (R6), pages built once
 * and only shown or hidden (R3), jumps only (R2):
 *
 *   +----------------------------------------------------------------------+
 *   | INCLUSIA  OVERVIEW          [SHOW MODE]  o ON AIR 4/4 | o USB 16 ch | o 105 phones | up 02:14:07 |   48 px
 *   +----------------------------------------------------------------------+
 *   |  a page: 608 px. OVERVIEW: summary line, four status cells, one column of levels per version     |
 *   +----------------------------------------------------------------------+
 *   | OVERVIEW AURACAST PHONES FILM SYSTEM SETUP     (START BROADCASTS) (STOP BROADCASTS, hold 2 s)     |   64 px
 *   +----------------------------------------------------------------------+
 *
 * inclusia.c: the frame, the tabs, the theme's timers. inclusia_overview.c: the summary line, the cells, the alarms sheet.
 * inclusia_levels.c: the one object that draws every column. The other five pages come in the next step (S4). Private to
 * this theme.
 */
#pragma once

#include "lvgl.h"
#include "ui_kit.h"

#define INC_W        1280
#define INC_H        720
#define INC_TOP_H    48
#define INC_BOTTOM_H 64
#define INC_PAGE_H   (INC_H - INC_TOP_H - INC_BOTTOM_H)
#define INC_MARGIN   24

/* The Cinema skin (app-player/assets/skins/cinema.json). */
#define INC_BG        0x090A0C
#define INC_PANEL     0x13161A
#define INC_RAISED    0x1D2128
#define INC_LINE      0x1F2329
#define INC_TEXT      0xE6E4DE
#define INC_DIM       0xA7ABB3
#define INC_FAINT     0x5A606A
#define INC_ACCENT    0xA9C4EE
#define INC_OK        0x6CC08A
#define INC_WARN      0xE8A33D
#define INC_ERR       0xF07167
#define INC_TRACK     0x22272F
#define INC_METER_LOW 0x4FAE72
#define INC_METER_MID 0xD9BE45
#define INC_METER_HI  0xE5603F
#define INC_HOLD      0xE6E4DE

extern const ui_tokens_t inc_tk;

/** A label at a fixed place and size: its text never moves anything else (R8). */
lv_obj_t *inc_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, int32_t x, int32_t y, int32_t w, int32_t h,
                    lv_text_align_t align);
/** A 1 px line, a plain fill. */
lv_obj_t *inc_rule(lv_obj_t *parent, uint32_t color, int32_t x, int32_t y, int32_t w, int32_t h);
/** An outlined button with flat states: a colour swap when pressed, no fade (R6). Signature as ui_confirm_button_t. */
lv_obj_t *inc_button(lv_obj_t *parent, const char *text, uint32_t color, int32_t w, int32_t h);
/** The colour of a ui_level_t as text. */
uint32_t inc_level_color(int level);
/** A small outlined word that is no button: a state. inc_pill_set() sizes it to its text. */
lv_obj_t *inc_pill(lv_obj_t *parent, int32_t x, int32_t y);
void inc_pill_set(lv_obj_t *pill, const char *text, uint32_t color);
/** An outlined word of a fixed size; the caller sets its text and colours. */
lv_obj_t *inc_chip(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h);
/** A name and its second line in a fixed place (R13): the largest size that holds the name, two lines of the smallest size
 *  when none does; then there is no second line. A second line that does not fit is left out, never cut. */
void inc_name_and_sub(lv_obj_t *name_label, lv_obj_t *sub_label, const char *name, const char *sub, int32_t w);
/** Style and state only when they change: LVGL redraws the object on every write, changed or not. */
void inc_text_color(lv_obj_t *o, uint32_t color);
void inc_bg_color(lv_obj_t *o, uint32_t color);
void inc_border_color(lv_obj_t *o, uint32_t color);
void inc_font(lv_obj_t *o, const lv_font_t *font);
void inc_hidden(lv_obj_t *o, bool hidden);
/** A label's text, only when it changed: setting the same text would redraw the label. */
void inc_set_text(lv_obj_t *label, const char *text);
/** inc_label() that wraps: its text may take the box's lines (R13). */
lv_obj_t *inc_wrap(lv_obj_t *parent, const lv_font_t *font, uint32_t color, int32_t x, int32_t y, int32_t w, int32_t h);
/** A small upper-case heading at a fixed place, with its text. */
lv_obj_t *inc_caps(lv_obj_t *parent, const char *text, int32_t x, int32_t y, int32_t w);
/** A transparent tap area with a click handler, over what is drawn at that place. */
lv_obj_t *inc_hit(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, lv_event_cb_t cb, void *user);
/* The same on the finger's press: for what only shows a page. The callback calls inc_press_answered() first. */
lv_obj_t *inc_hit_press(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, lv_event_cb_t cb, void *user);
/* A press has done its work: nothing more from this finger until it lifts (no click, no swipe). */
void inc_press_answered(void);
/** Style a button matrix as a row of the theme's buttons, one checked. Signature as ui_route_style_t.segments. */
void inc_segments(lv_obj_t *m, int32_t h);
/** A slider for action `a`, with room for a finger around its thin line. */
lv_obj_t *inc_slider(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t min);
/** Whether one line of `s` fits `w` pixels (R13). */
bool inc_line_fits(const char *s, const lv_font_t *font, int32_t w);
/** For a custom-drawn object: a fill, and a text, both only when they cross the area being redrawn. */
void inc_fill(lv_layer_t *layer, uint32_t color, int32_t x1, int32_t y1, int32_t x2, int32_t y2);
void inc_text(lv_layer_t *layer, const char *s, const lv_font_t *font, uint32_t color, int32_t x1, int32_t y1, int32_t x2,
              int32_t y2, lv_text_align_t align, int32_t letter_space);
/** Go to page `page` (a tab, or a SETUP section from INC_TAB_SETUP on), as ui_theme_show_page() does. */
void inc_show_page(int page);
/** The tab on show: a page's tick does nothing while another shows. */
int inc_tab_now(void);

/* The six tabs. SETUP's sections are pages of their own for the preview and for ui_route_show(). */
#define INC_TABS           6
#define INC_TAB_OVERVIEW   0
#define INC_TAB_AURACAST   1
#define INC_TAB_PHONES     2
#define INC_TAB_FILM       3
#define INC_TAB_SYSTEM     4
#define INC_TAB_SETUP      5
#define INC_SETUP_SECTIONS 6
#define INC_SETUP_ROUTER   2

/* ---- the pages: built once; slow() runs once a second and just before the page shows, only on the page on show ---- */
void inc_auracast_build(lv_obj_t *page, const ui_tokens_t *tk);
void inc_auracast_slow(void);
void inc_auracast_tick(void);  /* 10 times a second: the meters that moved */
void inc_phones_build(lv_obj_t *page, const ui_tokens_t *tk);
void inc_phones_slow(void);
void inc_film_build(lv_obj_t *page, const ui_tokens_t *tk);
void inc_film_slow(void);
void inc_film_tick(void);      /* the timecode and the big time */
void inc_system_build(lv_obj_t *page, const ui_tokens_t *tk);
void inc_system_slow(void);
void inc_setup_build(lv_obj_t *page, const ui_tokens_t *tk);
void inc_setup_section(int section);
int inc_setup_section_now(void);

/* ---- the details sheet over every page (inclusia_details.c) ---- */
void inc_details_build(lv_obj_t *scr);
void inc_details_slow(void);
/** A version's details: its USB channels, names, source, phones and reports, "Listen on the speaker". */
void inc_details_column(int column);
/** A board's long counters. */
void inc_details_board(int board);
void inc_details_close(void);
bool inc_details_open(void);
/** The fit audit: how many texts of a custom-drawn page did not fit their place. */
int inclusia_phones_unfit(void);

/* ---- OVERVIEW (inclusia_overview.c) ---- */
void inc_overview_build(lv_obj_t *page, const ui_tokens_t *tk);
void inc_overview_slow(void); /* once a second */
/** The preview: open or close the alarms sheet as a tap on the summary line does. */
void inclusia_alarms_open(bool open);
/** The preview's audit (R13): does this headline and "what to do" go on the summary line with no word cut? */
bool inclusia_summary_fits(const char *headline, const char *todo);

/* ---- the columns of levels (inclusia_levels.c) ---- */
lv_obj_t *inc_levels_create(lv_obj_t *page);
void inc_levels_tick(void);    /* 10 times a second: only what moved (bars, lamps, numbers) */
void inc_levels_bars(void);    /* the other levels ticks (CONFIG_HUB_UI_METER_MS below 100): only the bars that moved */
void inc_levels_slow(void);    /* once a second: the columns, the chips */
void inc_levels_sync(void);    /* all of it at once, as drawn from now on: when a page shows or the theme is rebuilt */
/** The fit audit: how many texts did not fit their column (never with dots), since the last refit. */
int inclusia_levels_unfit(void);
