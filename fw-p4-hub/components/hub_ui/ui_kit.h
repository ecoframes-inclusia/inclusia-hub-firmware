/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_kit - building blocks for themes (docs/ui.md, "Themes"): design tokens, a few styled
 * widgets, and binders that keep a widget equal to a model field (ui_model.h). Binders update
 * without animation and only when the value changes; they end with the widget.
 * For anything not covered here, observe the subject directly:
 *     lv_subject_add_observer_obj(ui_subject(UI_<ID>, i), my_cb, widget, user_data);
 * Private to hub_ui.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"
#include "ui_actions.h"
#include "ui_lang.h" /* TR(): the theme's texts come from the language packs */
#include "ui_model.h"
#include "sdkconfig.h"

/* Page changes by the side arrows: a slide (LVGL redraws the whole page every frame while it slides) or, with
 * CONFIG_HUB_UI_PAGE_JUMP, a jump (one redraw). Our choice; the preview always slides. */
#if CONFIG_HUB_UI_PAGE_JUMP
#define UI_PAGE_ANIM LV_ANIM_OFF
#else
#define UI_PAGE_ANIM LV_ANIM_ON
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* A theme's design tokens. Colours are 0xRRGGBB. */
typedef struct {
    uint32_t bg;                 /* screen background */
    uint32_t panel;              /* panels, tiles, header */
    uint32_t text;               /* main text */
    uint32_t dim;                /* secondary text */
    uint32_t on_fill;            /* text on a coloured fill: badges, buttons */
    uint32_t track;              /* empty part of meters */
    uint32_t bar;                /* navigation bars (tab row) */
    uint32_t line;               /* thin separators and outlines */
    uint32_t control;            /* buttons and button rows at rest, the selected tab */
    uint32_t level[UI_LEVELS];   /* ui_level_t: NEUTRAL, OK, WARN, ERROR (badges, bars, buttons) */
    uint32_t level_text[UI_LEVELS]; /* the same as text on the background (readable, often brighter) */
    uint32_t primary, secondary; /* LVGL base theme accents (focus, checked, tab underline, sliders) */
    bool dark;                   /* LVGL base theme in dark mode */
    const lv_font_t *font_xl, *font_l, *font_m;
    int32_t radius, pad, gap;                      /* panels */
    int32_t badge_radius, badge_pad_h, badge_pad_v;
    int32_t button_pad_h, button_pad_v;
} ui_tokens_t;

/** Start building on `scr` with `tk` (kept by pointer: make it static): sets the LVGL base theme. */
void ui_kit_begin(lv_display_t *disp, lv_obj_t *scr, const ui_tokens_t *tk);
const ui_tokens_t *ui_kit_tokens(void);

/* ---- widgets in the active tokens ---- */

/** Flex container; `panel` = rounded panel background and padding, else a transparent row/column. */
lv_obj_t *ui_box(lv_obj_t *parent, lv_flex_flow_t flow, bool panel);
lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text);
lv_obj_t *ui_badge(lv_obj_t *parent, const char *text); /* rounded label, NEUTRAL background */
lv_obj_t *ui_button(lv_obj_t *parent, const char *text, uint32_t color);
/** No scrollbar on `obj`, and none of the base theme's scrollbar styles: a page's tileview and tiles. */
void ui_scrollbar_off(lv_obj_t *obj);

/** Dropdown listing every theme, wired to UI_ACT_THEME (locked in show mode). */
lv_obj_t *ui_theme_picker(lv_obj_t *parent, int32_t width);
/** The same as a row of big buttons (button matrix, one checked); size it yourself. */
lv_obj_t *ui_theme_buttons(lv_obj_t *parent);

/* ---- binders: widget <- model field ---- */

/** Label text = text field; `empty` is shown while the field is "" (NULL: nothing). */
void ui_bind_text(lv_obj_t *label, ui_field_t f, int index, const char *empty);
/** Main background colour = map[int field] (e.g. tokens->level for a ui_level_t field). */
void ui_bind_bg(lv_obj_t *obj, ui_field_t f, int index, const uint32_t map[UI_LEVELS]);
/** Bar or slider indicator colour = map[int field]. */
void ui_bind_indicator(lv_obj_t *obj, ui_field_t f, int index, const uint32_t map[UI_LEVELS]);
/** Text colour = map[int field]. */
void ui_bind_text_color(lv_obj_t *obj, ui_field_t f, int index, const uint32_t map[UI_LEVELS]);
/** Hidden while the int field is 0. */
void ui_bind_visible(lv_obj_t *obj, ui_field_t f, int index);
/** Bar value = int field (no animation). */
void ui_bind_bar(lv_obj_t *bar, ui_field_t f, int index);

#ifdef __cplusplus
}
#endif
