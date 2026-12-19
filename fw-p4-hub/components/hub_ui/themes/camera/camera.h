/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * Theme "camera": the operator menu laid out like a Blackmagic camera's. A row of main tabs
 * (LIVE, TRANSMIT, CHECKS, SETUP), each with numbered pages that are swiped or stepped through
 * (tall arrows at the sides, page dots), large touch targets, and a status strip at the bottom of
 * every page: setup/show mode, on-air state per broadcast, laptop USB, uptime, START and STOP
 * (hold 2 s).
 *
 * camera.c builds the frame (tabs, pager, strip) and builds only the tab on show; camera_pages.c
 * builds the pages. Private to this theme.
 */
#pragma once

#include "lvgl.h"
#include "ui_kit.h"

extern const ui_tokens_t camera_tk;

/**
 * Build the camera layout on `scr` with tokens `tk` (static: the widgets keep pointers into it).
 * Every colour and font of the layout comes from `tk`, so a colour variant is a second ui_theme_t
 * whose build() calls this with its own tokens.
 */
void camera_build(lv_display_t *disp, lv_obj_t *scr, const ui_tokens_t *tk);

/* Touch targets and bars, in pixels (the panels are 1280 x 720 and 1280 x 800). */
#define CAM_STRIP_H    84 /* status strip */
#define CAM_TAB_H      72 /* main tab row */
#define CAM_ARROW_W    96 /* page arrows, full page height */
#define CAM_DOTS_H     40 /* page dots and title under the page */
#define CAM_BUTTON_H   96 /* big buttons on the pages */

/* A page: its tab, file id for the preview, what it shows (UI_PAGE_*), title, builder. */
typedef struct {
    int tab;
    const char *id;
    unsigned role;
    ui_text_t title; /* a text of the language packs */
    void (*build)(lv_obj_t *page, const ui_tokens_t *tk);
} camera_page_t;

#define CAMERA_TABS  4
#define CAMERA_PAGES 14
#define CAMERA_PHONE_PAGE  "live-3" /* LIVE 3-5, the plan's phone-only streams (ADR-0019, ADR-0025), four to a page */
#define CAMERA_PHONE_PAGES UI_PS_PAGES_MAX /* there: the first UI_PS_PAGES of them, the last pages of LIVE */
extern const ui_text_t camera_tab_names[CAMERA_TABS];
extern const char *const camera_tab_icons[CAMERA_TABS];
extern const camera_page_t camera_pages[CAMERA_PAGES]; /* grouped by tab, in tab order */

/* Helpers shared by the page builders (camera.c). */
lv_obj_t *camera_big_button(lv_obj_t *parent, const char *text, uint32_t color, int32_t w, int32_t h);
lv_obj_t *camera_row(lv_obj_t *parent, const char *label, int32_t label_w); /* "label   <children>" */
