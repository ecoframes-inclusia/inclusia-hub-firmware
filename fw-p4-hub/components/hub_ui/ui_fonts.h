/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_fonts - the three UI font sizes, shared by every theme (docs/ui.md, "Fonts").
 * Montserrat covers ASCII only; Greek, accented Latin, Cyrillic and typographic punctuation come
 * from Noto Sans Medium at the same sizes, attached as LVGL fallback fonts. Private to hub_ui.
 */
#pragma once

#include <stdbool.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Filled by ui_fonts_init(): Montserrat 40 / 28 / 20 (or the largest configured sizes below
 * them) with the Noto Sans glyphs as fallback. Use them by address, e.g. &ui_font_m. */
extern lv_font_t ui_font_xl, ui_font_l, ui_font_m;

/* Manrope (fonts/ui_font_hifi_*.c): Light 40 / Light 28 / Regular 20, the whole character set,
 * with the fonts above as fallback for LVGL's symbols. The Hi-Fi blue theme's fonts. */
extern lv_font_t ui_font_hifi_xl, ui_font_hifi_l, ui_font_hifi_m;

/* Noto Sans Regular (fonts/ui_font_inc_*.c): 12 / 13 / 14 / 16 / 20 px, with the icons below as fallback from 13 px up; and
 * the levels' equal-width digits at 17 px (digits, minus, point, L, R only). The "inclusia" theme's fonts (plan R9). */
extern lv_font_t ui_font_inc_xs, ui_font_inc_s, ui_font_inc_m, ui_font_inc_l, ui_font_inc_xl, ui_font_inc_num;
extern lv_font_t ui_font_inc_big; /* 32 px: titles, big values */
extern const lv_font_t *const ui_font_inc_huge; /* 96 px: digits and a colon, the film's time */

/* The icons drawn as text (Material Symbols Outlined, fonts/ui_font_inc_icons_*.c): UTF-8 of their code points. */
#define UI_ICON_CHECK        "\xEE\x97\x8A" /* U+E5CA */
#define UI_ICON_CHECK_CIRCLE "\xEE\xA1\xAC" /* U+E86C */
#define UI_ICON_CLOSE        "\xEE\x97\x8D" /* U+E5CD */
#define UI_ICON_ERROR        "\xEE\x80\x80" /* U+E000 */
#define UI_ICON_WARNING      "\xEE\x80\x82" /* U+E002 */
#define UI_ICON_HEADPHONES   "\xEE\x8C\x90" /* U+E310 */
#define UI_ICON_PHONE        "\xEE\x8C\xAC" /* U+E32C */
#define UI_ICON_SPEAKER      "\xEE\x81\x90" /* U+E050 */
#define UI_ICON_LINE         "\xEE\xA0\xB7" /* U+E837 */

void ui_fonts_init(void);

/** True when every character of the UTF-8 string has a real glyph in `font` or its fallbacks. */
bool ui_font_renders(const lv_font_t *font, const char *utf8);

#ifdef __cplusplus
}
#endif
