/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_theme - the touchscreen's look and layout as exchangeable themes (docs/ui.md, "Themes").
 *
 * A theme builds the whole UI on an empty screen: layout, colours, fonts and which data it shows.
 * It reads data only through the model (ui_model.h: bind widgets to subjects) and acts only
 * through ui_connect() (ui_actions.h), so every theme keeps the same data and the same safety
 * rules. The theme at start is CONFIG_HUB_UI_THEME; the operator switches from the theme picker
 * (ui_theme_picker() or ui_theme_buttons() in ui_kit.h, not in show mode). The choice is not
 * saved: a restart brings back CONFIG_HUB_UI_THEME. Private to hub_ui.
 *
 * New theme: copy themes/camera/, give it a new id, add it to s_themes[] in ui_theme.c.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "ui_lang.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What a page shows, as bits: the preview's screenshot script picks pages by these. */
enum { UI_PAGE_STATUS = 1, UI_PAGE_TX = 2, UI_PAGE_TOOLS = 8 };

typedef struct {
    const char *id;    /* "camera": lower case letters, digits and '-' (Kconfig, -Theme, shot names) */
    ui_text_t label;   /* "Camera": shown in the theme picker (a text of the language packs) */
    /* Build the UI on `scr`, a new empty screen already shown on `disp`: call ui_kit_begin()
     * first, then create the widgets and bind them. Include a theme picker, or the operator
     * cannot switch back without a restart. */
    void (*build)(lv_display_t *disp, lv_obj_t *scr);
    /* Pages the screen can show, for the PC preview's screenshots. page_ids name the files
     * ("live-1", "transmit-2", ...); page_roles gives each page's UI_PAGE_* bits; show_page
     * switches without animation. */
    int pages;
    const char *const *page_ids;
    const uint8_t *page_roles;
    void (*show_page)(int page);
    /* Whether page `page` is there now: a page shown only for some data (the phone-only streams of
     * ADR-0019) is not while it has none; show_page() then does not go to it. NULL = every page is. */
    bool (*page_shown)(int page);
    /* The page on show now (a rebuild for another language comes back to it). NULL = the first. */
    int (*page_now)(void);
    /* The screen goes dark or comes back: a theme with timers of its own stops them while dark, and reads fresh before it
     * is drawn again (plan R5, R12). NULL = nothing of its own runs. */
    void (*set_dark)(bool dark);
} ui_theme_t;

int ui_theme_count(void);
const ui_theme_t *ui_theme_get(int index); /* NULL when out of range */
int ui_theme_find(const char *id);         /* -1 when unknown */
int ui_theme_active(void);

/** The theme used by the next ui_screens_create() (the PC preview's -Theme). False if unknown. */
bool ui_theme_set_start(const char *id);
/** Index of the theme to build at start: the one set above, else CONFIG_HUB_UI_THEME, else 0. */
int ui_theme_start_index(void);

/**
 * Replace the screen with theme `index` now. Never call it from an event of a widget on the
 * current screen (it deletes that screen): use ui_theme_select() there.
 */
void ui_theme_build(lv_display_t *disp, int index);

/** Switch to theme `index` once the current event is over (the theme picker). */
void ui_theme_select(int index);

/** "Camera\n..." : the theme labels for a dropdown or roller, in index order. */
const char *ui_theme_options(void);

/** Theme `index`'s name in the screen's language ("" when out of range). */
const char *ui_theme_label(int index);

/**
 * Show the screen in language pack `lang` (ui_lang.h; the model's UI_LANG): the model's texts at once, then
 * the active theme is built again on the page it shows, once the current event is over. Nothing when it is
 * the language already shown.
 */
void ui_theme_set_language(int lang);

/* The active theme's pages (for the preview). */
int ui_theme_page_count(void);
const char *ui_theme_page_id(int page);
unsigned ui_theme_page_role(int page); /* UI_PAGE_* bits */
void ui_theme_show_page(int page);
bool ui_theme_page_shown(int page); /* the page is there now (ui_theme_t.page_shown) */
int ui_theme_page_now(void);         /* the page on show (ui_theme_t.page_now; 0 without it) */
void ui_theme_set_dark(bool dark);   /* the active theme's set_dark, if any */

#ifdef __cplusplus
}
#endif
