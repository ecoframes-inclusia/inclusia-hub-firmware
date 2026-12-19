/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "hifi-blue": the operator screen as a modern hi-fi display. Deep navy, blue to cyan
 * accents after the glowing blue meters of classic hi-fi, thin 1-2 px lines instead of filled
 * boxes, Manrope Light, and a row of full-screen pages that slide left and right:
 *
 *   +----------------------------------------------------------------------+
 *   | 01  SHOW                       o ON AIR  o INT o EL o AD o KIDS | up 01:14:03 |
 *   +----------------------------------------------------------------------+   <- thin line
 *   |  page (slide left / right): SHOW has four vertical level meters      |
 *   +----------------------------------------------------------------------+
 *   | ( SETUP )        - - == - - - - - (page lines, tap)   ( START ) ( STOP ) |
 *   +----------------------------------------------------------------------+
 *
 * SETUP is not in that row: the SETUP button opens a row of its own (S1 SETUP, S2 CHANNEL ROUTER
 * in the status bar), and a second tap brings back the page it came from. The last pages of the main
 * row, 09 PHONE ONLY to 11 PHONE ONLY 3 (the phone-only streams of ADR-0019 in this film's plan,
 * ADR-0025, four to a page), are in the row only while it lists that many: without, the row and its page
 * lines are as they were before them.
 *
 * hifi.c builds the frame and keeps only the page on show built (a slide builds the next one
 * as it comes into view); hifi_show.c builds the SHOW page, hifi_pages.c the others. Private to
 * this theme. The LVGL heap is 128 KB: where many small parts would each need an object (the
 * meters and their scale, the page lines, the LEDs), the theme draws them instead.
 */
#pragma once

#include "lvgl.h"
#include "ui_kit.h"

extern const ui_tokens_t hifi_tk;

/** Build the Hi-Fi layout with tokens `tk` (static); a colour variant calls this with its own. */
void hifi_build(lv_display_t *disp, lv_obj_t *scr, const ui_tokens_t *tk);

/* Sizes in pixels (the panels are 1280 x 720 and 1280 x 800). */
#define HIFI_TOP_H    64 /* status bar */
#define HIFI_BOTTOM_H 84 /* mode, page lines, START, STOP */
#define HIFI_PAD_X    28 /* side margin of bars and pages */
#define HIFI_PAGE_Y   16 /* top and bottom padding of a page */
#define HIFI_BUTTON_H 64
#define HIFI_LABEL_W  230 /* label column of the label / value rows */
#define HIFI_LED_D    10  /* the round LEDs of the pills and lamps */
#define HIFI_LED_GAP  8   /* between an LED and its text */

/* Accent colours beyond the tokens (the meter gradient: bottom, top). */
#define HIFI_BLUE_DEEP 0x1D5BFF
#define HIFI_CYAN      0x5FD8FF
#define HIFI_PEAK      0xD6ECFF

typedef struct {
    const char *id;    /* file id for the preview: "show", "s31-1", ... */
    unsigned role;     /* UI_PAGE_* */
    ui_text_t title;   /* in the status bar: "SHOW" (a text of the language packs) */
    void (*build)(lv_obj_t *page, const ui_tokens_t *tk);
} hifi_page_t;

/* hifi_pages[]: the main row first, then the setup row. */
#define HIFI_MAIN_PAGES  11 /* SHOW ... SHOW MODE, PHONE ONLY 1-3: the row the operator slides through */
#define HIFI_PHONE_PAGE  8  /* the first PHONE ONLY page: they are the last of the row, so no page moves */
#define HIFI_PHONE_PAGES UI_PS_PAGES_MAX /* in the row: the first UI_PS_PAGES of them */
#define HIFI_SETUP_PAGES 2 /* the SETUP button's own row: SETUP, CHANNEL ROUTER */
#define HIFI_PAGES       (HIFI_MAIN_PAGES + HIFI_SETUP_PAGES)
extern const hifi_page_t hifi_pages[HIFI_PAGES];

/* ---- shared pieces (hifi.c) ---- */

/** Outlined button: a thin border and text in `color`; filled lightly while pressed or checked. */
lv_obj_t *hifi_button(lv_obj_t *parent, const char *text, uint32_t color, int32_t w, int32_t h);
/** A label with a round LED drawn in its left padding (dark until hifi_led_set()). */
lv_obj_t *hifi_led(lv_obj_t *parent, const lv_font_t *font, uint32_t text_color, const char *text);
/** Colour of the LED of a hifi_led() label; lit = filled, otherwise only its outline. */
void hifi_led_set(lv_obj_t *led, uint32_t color, bool lit);
/** "o TEXT" in a thin outlined pill; outline, dot and text follow the level field. */
lv_obj_t *hifi_pill(lv_obj_t *parent, ui_field_t text, ui_field_t level, int index);
/** "o TEXT" without outline (status bar); dot and text colour follow the level field. */
lv_obj_t *hifi_status(lv_obj_t *parent, ui_field_t text, ui_field_t level, int index, bool dim_text);
/** Upper-case label with letter spacing, in the dim text colour. */
lv_obj_t *hifi_caps(lv_obj_t *parent, const char *text);
/** A row "LABEL    value" with a thin line under it; returns the row (the value goes in it). */
lv_obj_t *hifi_row(lv_obj_t *parent, const char *label);
/** Label bound to a text field, wrapping, filling the rest of a row. */
lv_obj_t *hifi_value(lv_obj_t *row, const lv_font_t *font, ui_field_t f, int index);
/** Page title "S31 #1  board A" with room on the right for a pill; returns the row. */
lv_obj_t *hifi_title(lv_obj_t *page, const char *title, const char *sub);
/** Style a button matrix as a row of outlined buttons (one checked, lit in the accent). */
void hifi_segments(lv_obj_t *m, int32_t h);
