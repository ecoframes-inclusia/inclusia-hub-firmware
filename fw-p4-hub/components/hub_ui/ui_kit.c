/*
 * SPDX-FileCopyrightText: 2026 EcoFrames non-profit organisation and contributors
 * SPDX-License-Identifier: Apache-2.0
 */
/*
 * ui_kit - design tokens, styled widgets and model binders for themes (ui_kit.h).
 */
#include "ui_kit.h"

#include <string.h>

#include "sdkconfig.h"


#include "ui_theme.h"

static const ui_tokens_t *s_tk;

void ui_kit_begin(lv_display_t *disp, lv_obj_t *scr, const ui_tokens_t *tk)
{
    s_tk = tk;
    lv_theme_t *th = lv_theme_default_init(disp, lv_color_hex(tk->primary), lv_color_hex(tk->secondary), tk->dark,
                                           tk->font_m);
    lv_display_set_theme(disp, th);
    lv_theme_apply(scr); /* the screen was created under the previous theme */
}

const ui_tokens_t *ui_kit_tokens(void)
{
    return s_tk;
}

/* ------------------------------------------------------------------------- */
/* Widgets                                                                    */
/* ------------------------------------------------------------------------- */

/* LV_SCROLLBAR_MODE_OFF only hides the scrollbar. The default theme's scrollbar style still fades 80 ms whenever the object
 * scrolls (styles.scrollbar with trans_normal, LV_STATE_SCROLLED), and each step of the fade invalidates the whole
 * object, so every page jump drew the whole tile area three times (bench 2026-11-02, de71df48: 3 full renders, 609-1078 ms
 * a jump, docs/ui.md "Measuring the screen"). Without the styles the state change compares as no change at all. */
void ui_scrollbar_off(lv_obj_t *obj)
{
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_style(obj, NULL, LV_PART_SCROLLBAR | LV_STATE_ANY);
}

lv_obj_t *ui_box(lv_obj_t *parent, lv_flex_flow_t flow, bool panel)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_flex_flow(o, flow);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_radius(o, panel ? s_tk->radius : 0, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(s_tk->panel), 0);
    lv_obj_set_style_bg_opa(o, panel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(o, panel ? s_tk->pad : 0, 0);
    lv_obj_set_style_pad_gap(o, s_tk->gap, 0);
    return o;
}

lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, text);
    return l;
}

lv_obj_t *ui_badge(lv_obj_t *parent, const char *text)
{
    lv_obj_t *l = ui_label(parent, s_tk->font_m, s_tk->on_fill, text);
    lv_obj_set_style_bg_opa(l, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(l, lv_color_hex(s_tk->level[UI_LEVEL_NEUTRAL]), 0);
    lv_obj_set_style_radius(l, s_tk->badge_radius, 0);
    lv_obj_set_style_pad_hor(l, s_tk->badge_pad_h, 0);
    lv_obj_set_style_pad_ver(l, s_tk->badge_pad_v, 0);
    return l;
}

lv_obj_t *ui_button(lv_obj_t *parent, const char *text, uint32_t color)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_pad_hor(b, s_tk->button_pad_h, 0);
    lv_obj_set_style_pad_ver(b, s_tk->button_pad_v, 0);
    lv_obj_t *l = ui_label(b, s_tk->font_m, s_tk->on_fill, text);
    lv_obj_center(l);
    return b;
}

lv_obj_t *ui_theme_picker(lv_obj_t *parent, int32_t width)
{
    lv_obj_t *dd = lv_dropdown_create(parent);
    lv_dropdown_set_options(dd, ui_theme_options());
    lv_obj_set_width(dd, width);
    ui_connect(dd, UI_ACT_THEME);
    return dd;
}

lv_obj_t *ui_theme_buttons(lv_obj_t *parent)
{
    static const char *map[9]; /* the button matrix keeps this pointer */
    int n = ui_theme_count() < 8 ? ui_theme_count() : 8;
    for (int i = 0; i < n; i++) {
        map[i] = ui_theme_label(i);
    }
    map[n] = "";
    lv_obj_t *m = lv_buttonmatrix_create(parent);
    lv_buttonmatrix_set_map(m, map);
    ui_connect(m, UI_ACT_THEME);
    return m;
}

/* ------------------------------------------------------------------------- */
/* Binders                                                                    */
/* ------------------------------------------------------------------------- */

static uint32_t map_color(const uint32_t *map, int32_t v)
{
    return map[v < 0 ? 0 : v >= UI_LEVELS ? UI_LEVELS - 1 : v];
}

static void text_observer(lv_observer_t *o, lv_subject_t *s)
{
    lv_obj_t *l = lv_observer_get_target_obj(o);
    const char *empty = lv_observer_get_user_data(o);
    const char *v = lv_subject_get_string(s);
    const char *text = v[0] || empty == NULL ? v : empty;
    if (strcmp(lv_label_get_text(l), text) != 0) {
        lv_label_set_text(l, text);
#if CONFIG_HUB_UI_LABEL_GROW_ONLY
        /* A live label's box only grows (min_width = the widest text so far): a value whose digits get narrower
         * no longer shrinks the label, so its flex row is not laid out again and its neighbours do not move, which
         * would redraw them all (bench 2026-11-01: renders of 50-260 ms once a second on an idle page). Only
         * content-sized labels; a fixed width stays as the theme set it. */
        if (lv_obj_get_style_width(l, LV_PART_MAIN) == LV_SIZE_CONTENT) {
            const int32_t w = lv_obj_get_self_width(l) + lv_obj_get_style_pad_left(l, LV_PART_MAIN) +
                              lv_obj_get_style_pad_right(l, LV_PART_MAIN) +
                              2 * lv_obj_get_style_border_width(l, LV_PART_MAIN);
            if (w > lv_obj_get_style_min_width(l, LV_PART_MAIN)) {
                lv_obj_set_style_min_width(l, w, LV_PART_MAIN);
            }
        }
#endif
    }
}

void ui_bind_text(lv_obj_t *label, ui_field_t f, int index, const char *empty)
{
    lv_subject_add_observer_obj(ui_subject(f, index), text_observer, label, (void *)empty);
}

static void bg_observer(lv_observer_t *o, lv_subject_t *s)
{
    uint32_t c = map_color(lv_observer_get_user_data(o), lv_subject_get_int(s));
    lv_obj_set_style_bg_color(lv_observer_get_target_obj(o), lv_color_hex(c), 0);
}

void ui_bind_bg(lv_obj_t *obj, ui_field_t f, int index, const uint32_t map[UI_LEVELS])
{
    lv_subject_add_observer_obj(ui_subject(f, index), bg_observer, obj, (void *)map);
}

static void indicator_observer(lv_observer_t *o, lv_subject_t *s)
{
    uint32_t c = map_color(lv_observer_get_user_data(o), lv_subject_get_int(s));
    lv_obj_set_style_bg_color(lv_observer_get_target_obj(o), lv_color_hex(c), LV_PART_INDICATOR);
}

void ui_bind_indicator(lv_obj_t *obj, ui_field_t f, int index, const uint32_t map[UI_LEVELS])
{
    lv_subject_add_observer_obj(ui_subject(f, index), indicator_observer, obj, (void *)map);
}

static void text_color_observer(lv_observer_t *o, lv_subject_t *s)
{
    uint32_t c = map_color(lv_observer_get_user_data(o), lv_subject_get_int(s));
    lv_obj_set_style_text_color(lv_observer_get_target_obj(o), lv_color_hex(c), 0);
}

void ui_bind_text_color(lv_obj_t *obj, ui_field_t f, int index, const uint32_t map[UI_LEVELS])
{
    lv_subject_add_observer_obj(ui_subject(f, index), text_color_observer, obj, (void *)map);
}

static void visible_observer(lv_observer_t *o, lv_subject_t *s)
{
    lv_obj_set_hidden(lv_observer_get_target_obj(o), lv_subject_get_int(s) == 0);
}

void ui_bind_visible(lv_obj_t *obj, ui_field_t f, int index)
{
    lv_subject_add_observer_obj(ui_subject(f, index), visible_observer, obj, NULL);
}

static void bar_observer(lv_observer_t *o, lv_subject_t *s)
{
    lv_bar_set_value(lv_observer_get_target_obj(o), lv_subject_get_int(s), LV_ANIM_OFF);
}

void ui_bind_bar(lv_obj_t *bar, ui_field_t f, int index)
{
    lv_subject_add_observer_obj(ui_subject(f, index), bar_observer, bar, NULL);
}
