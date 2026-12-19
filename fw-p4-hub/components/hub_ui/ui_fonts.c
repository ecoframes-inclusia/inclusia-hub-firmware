/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_fonts - Montserrat plus Noto Sans fallback glyphs at the three UI sizes (ui_fonts.h).
 */
#include "ui_fonts.h"

#include <stdint.h>

#include "sdkconfig.h"

/* ---- the largest configured Montserrat sizes (docs/ui.md lists the sdkconfig lines) ---- */
#if CONFIG_LV_FONT_MONTSERRAT_40
#define BASE_XL (&lv_font_montserrat_40)
#elif CONFIG_LV_FONT_MONTSERRAT_36
#define BASE_XL (&lv_font_montserrat_36)
#elif CONFIG_LV_FONT_MONTSERRAT_32
#define BASE_XL (&lv_font_montserrat_32)
#elif CONFIG_LV_FONT_MONTSERRAT_28
#define BASE_XL (&lv_font_montserrat_28)
#else
#define BASE_XL LV_FONT_DEFAULT
#endif

#if CONFIG_LV_FONT_MONTSERRAT_28
#define BASE_L (&lv_font_montserrat_28)
#elif CONFIG_LV_FONT_MONTSERRAT_24
#define BASE_L (&lv_font_montserrat_24)
#elif CONFIG_LV_FONT_MONTSERRAT_22
#define BASE_L (&lv_font_montserrat_22)
#elif CONFIG_LV_FONT_MONTSERRAT_20
#define BASE_L (&lv_font_montserrat_20)
#else
#define BASE_L LV_FONT_DEFAULT
#endif

#if CONFIG_LV_FONT_MONTSERRAT_20
#define BASE_M (&lv_font_montserrat_20)
#elif CONFIG_LV_FONT_MONTSERRAT_18
#define BASE_M (&lv_font_montserrat_18)
#elif CONFIG_LV_FONT_MONTSERRAT_16
#define BASE_M (&lv_font_montserrat_16)
#else
#define BASE_M LV_FONT_DEFAULT
#endif

/* Noto Sans Medium at the same sizes (fonts/ui_font_intl_*.c, tools/fonts/make_ui_fonts.py). */
LV_FONT_DECLARE(ui_font_intl_20)
LV_FONT_DECLARE(ui_font_intl_28)
LV_FONT_DECLARE(ui_font_intl_40)
LV_FONT_DECLARE(ui_font_hifi_20)
LV_FONT_DECLARE(ui_font_hifi_28)
LV_FONT_DECLARE(ui_font_hifi_40)
LV_FONT_DECLARE(ui_font_inc_12)
LV_FONT_DECLARE(ui_font_inc_13)
LV_FONT_DECLARE(ui_font_inc_14)
LV_FONT_DECLARE(ui_font_inc_16)
LV_FONT_DECLARE(ui_font_inc_20)
LV_FONT_DECLARE(ui_font_inc_num_17)
LV_FONT_DECLARE(ui_font_inc_32)
LV_FONT_DECLARE(ui_font_inc_huge_96)
LV_FONT_DECLARE(ui_font_inc_icons_14)
LV_FONT_DECLARE(ui_font_inc_icons_16)
LV_FONT_DECLARE(ui_font_inc_icons_22)

lv_font_t ui_font_xl, ui_font_l, ui_font_m;
lv_font_t ui_font_hifi_xl, ui_font_hifi_l, ui_font_hifi_m;
lv_font_t ui_font_inc_xs, ui_font_inc_s, ui_font_inc_m, ui_font_inc_l, ui_font_inc_xl, ui_font_inc_num, ui_font_inc_big;
const lv_font_t *const ui_font_inc_huge = &ui_font_inc_huge_96;

void ui_fonts_init(void)
{
    ui_font_xl = *BASE_XL;
    ui_font_xl.fallback = &ui_font_intl_40;
    ui_font_l = *BASE_L;
    ui_font_l.fallback = &ui_font_intl_28;
    ui_font_m = *BASE_M;
    ui_font_m.fallback = &ui_font_intl_20;

    ui_font_hifi_xl = ui_font_hifi_40;
    ui_font_hifi_xl.fallback = &ui_font_xl;
    ui_font_hifi_l = ui_font_hifi_28;
    ui_font_hifi_l.fallback = &ui_font_l;
    ui_font_hifi_m = ui_font_hifi_20;
    ui_font_hifi_m.fallback = &ui_font_m;

    ui_font_inc_xs = ui_font_inc_12;
    ui_font_inc_s = ui_font_inc_13;
    ui_font_inc_s.fallback = &ui_font_inc_icons_14;
    ui_font_inc_m = ui_font_inc_14;
    ui_font_inc_m.fallback = &ui_font_inc_icons_14;
    ui_font_inc_l = ui_font_inc_16;
    ui_font_inc_l.fallback = &ui_font_inc_icons_16;
    ui_font_inc_xl = ui_font_inc_20;
    ui_font_inc_xl.fallback = &ui_font_inc_icons_22;
    ui_font_inc_num = ui_font_inc_num_17;
    ui_font_inc_big = ui_font_inc_32;
    ui_font_inc_big.fallback = &ui_font_inc_xl;
}

bool ui_font_renders(const lv_font_t *font, const char *utf8)
{
    const uint8_t *p = (const uint8_t *)utf8;
    while (*p) {
        uint32_t c;
        int n;
        if (*p < 0x80) {
            c = *p;
            n = 1;
        } else if ((*p & 0xE0) == 0xC0) {
            c = *p & 0x1Fu;
            n = 2;
        } else if ((*p & 0xF0) == 0xE0) {
            c = *p & 0x0Fu;
            n = 3;
        } else if ((*p & 0xF8) == 0xF0) {
            c = *p & 0x07u;
            n = 4;
        } else {
            return false;
        }
        for (int k = 1; k < n; k++) {
            if ((p[k] & 0xC0) != 0x80) {
                return false;
            }
            c = (c << 6) | (p[k] & 0x3Fu);
        }
        p += n;
        lv_font_glyph_dsc_t g;
        if (c >= 0x20 && (!lv_font_get_glyph_dsc(font, &g, c, 0) || g.is_placeholder)) {
            return false;
        }
    }
    return true;
}
